// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetRegistry/AssetRegistryModule.h"
#include "Utilities/QuestPublicationFiles.h"
#include "GameplayTagsSettings.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Components/QuestGiverComponent.h"
#include "Components/QuestObserverComponent.h"
#include "DataTableEditorUtils.h"
#include "Editor.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Engine/DataTable.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Engine/World.h"
#include "Framework/Commands/UICommandList.h"
#include "K2Node_VariableGet.h"
#include "K2Node_VariableSet.h"
#include "Graph/QuestlineGraphSchema.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Misc/AutomationTest.h"
#include "HAL/PlatformFileManager.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/FileHelper.h"
#include "Misc/ScopeExit.h"
#include "Nodes/QuestlineNode_Entry.h"
#include "Nodes/QuestlineNode_Exit.h"
#include "Nodes/QuestlineNode_Knot.h"
#include "Nodes/QuestlineNode_Quest.h"
#include "Nodes/QuestlineNode_LinkedQuestline.h"
#include "Nodes/QuestlineNode_Step.h"
#include "Nodes/Utility/QuestlineNode_Reward.h"
#include "Objectives/CountingQuestObjective.h"
#include "PackageTools.h"
#include "Quests/QuestNodeBase.h"
#include "Quests/QuestlineGraph.h"
#include "Resolver/QuestBundleDiff.h"
#include "Resolver/QuestImportMapping.h"
#include "Resolver/QuestMappingSource.h"
#include "Resolver/QuestBundleTransforms.h"
#include "Resolver/QuestDataBundle.h"
#include "Resolver/QuestGraphBuilder.h"
#include "Resolver/QuestImportOperations.h"
#include "Resolver/QuestExportOperations.h"
#include "Resolver/QuestFlowConventions.h"
#include "Resolver/QuestInPlaceApply.h"
#include "Resolver/QuestInPlacePlan.h"
#include "Resolver/QuestInPlacePlanner.h"
#include "Resolver/QuestInstancedChildren.h"
#include "Resolver/QuestNodeIdentity.h"
#include "Resolver/QuestPlanBroker.h"
#include "Resolver/QuestRowApply.h"
#include "Resolver/QuestRowPlanner.h"
#include "Resolver/QuestRowRestore.h"
#include "Resolver/TsvQuestDataFormat.h"
#include "Resolver/JsonQuestDataFormat.h"
#include "Quests/QuestStep.h"
#include "Rewards/XPReward.h"
#include "ScopedTransaction.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "HAL/PlatformFileManager.h"
#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#endif
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "Kismet2/StructureEditorUtils.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Resolver/QuestDataFormatIO.h"
#include "Resolver/QuestExportOutput.h"
#include "Resolver/QuestPlanReport.h"
#include "Rewards/LootTableReward.h"
#include "Rewards/AmountReward.h"
#include "Tests/QuestResolverTestRow.h"
#include "Tests/QuestGraphFixture.h"
#include "Tests/QuestOperationTestObjects.h"
#include "Toolkit/QuestlineGraphEditor.h"
#include "Toolkit/QuestlineGraphEditorCommands.h"
#include "UObject/LinkerInstancingContext.h"
#include "UObject/SavePackage.h"
#include "Utilities/QuestlineGraphCompiler.h"
#include "Utilities/ScopedFixtureGameplayTags.h"
#include "Utilities/SimpleQuestEditorUtils.h"
#include "Components/QuestGiverComponent.h"
#include "Quests/Types/QuestOutcomeTags.h"



namespace
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	UQuestImportMapping* MakeMapping()
	{
		UQuestImportMapping* M = NewObject<UQuestImportMapping>(GetTransientPackage());
		M->DiscriminatorColumn = TEXT("type");
		return M;
	}

	// One node kind answering to the given source values, the first of which is its PrimaryValue.
	void AddKind(UQuestImportMapping& M, TSubclassOf<UQuestlineNodeBase> Class, std::initializer_list<const TCHAR*> Values)
	{
		FQuestDiscriminatorClass Entry;
		Entry.NodeClass = TSoftClassPtr<UQuestlineNodeBase>(Class);
		for (const TCHAR* V : Values) { Entry.Values.Add(V); }
		Entry.PrimaryValue = Entry.Values.Num() > 0 ? Entry.Values[0] : FString();
		M.DiscriminatorClasses.Add(MoveTemp(Entry));
	}

	void AddBinding(UQuestImportMapping& M, const TCHAR* SourceColumn, const TCHAR* TargetProperty,
	                EQuestAbsentFieldPolicy Policy = EQuestAbsentFieldPolicy::Preserve)
	{
		FQuestColumnBinding B;
		B.SourceColumn = SourceColumn;
		B.TargetProperty = TargetProperty;
		B.AbsentPolicy = Policy;
		M.Bindings.Add(MoveTemp(B));
	}
	
	// Content cells as "rowkey/column" -> value, ignoring table grouping and column ORDER. The round-trip is a claim about
	// CONTENT, not layout: the reverse pass legitimately rebuilds column order and merges tables.
	TMap<FString, FString> FlattenContent(const FQuestDataBundle& B)
	{
		TMap<FString, FString> Out;
		for (const TPair<FString, FQuestDataTable>& TP : B.TablesByType)
		{
			if (TP.Key == TEXT("questline_graph")) continue;
			for (const FQuestDataRow& R : TP.Value.Rows)
			{
				for (const TPair<FString, FQuestDataValue>& C : R.Cells)
				{
					if (C.Value.Kind != EQuestDataValueKind::Empty)
					{
						Out.Add(R.Key + TEXT("/") + C.Key, C.Value.StringForm);
					}
				}
			}
		}
		return Out;
	}

	void AddRow(FQuestDataTable& T, const TCHAR* Key, std::initializer_list<TPair<const TCHAR*, const TCHAR*>> Cells)
	{
		FQuestDataRow R;
		R.Key = Key;
		for (const TPair<const TCHAR*, const TCHAR*>& C : Cells)
		{
			R.Cells.Add(C.Key, FQuestDataValue::MakeString(C.Value));
			T.Columns.AddUnique(C.Key);
		}
		T.Rows.Add(MoveTemp(R));
	}

	/**
	 * Read an int UPROPERTY by name. The reward classes keep their fields protected, and reflection is not a workaround
	 * here - it is the same surface RestoreQuestRowProperties writes through, so an assertion made this way exercises
	 * exactly the path the pipeline uses. Returns MIN_int32 for a missing property so a renamed field fails loudly
	 * instead of reading as a plausible zero.
	 */
	int32 ReadIntProperty(const UObject* Obj, const TCHAR* PropName)
	{
		if (!Obj) { return MIN_int32; }
		const FIntProperty* Prop = FindFProperty<FIntProperty>(Obj->GetClass(), FName(PropName));
		return Prop ? Prop->GetPropertyValue_InContainer(Obj) : MIN_int32;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_RoundTripVocabulary, "SimpleQuest.Resolver.RoundTrip.Vocabulary", TestFlags)
bool FQuestResolver_RoundTripVocabulary::RunTest(const FString& Parameters)
{
	// THE property that keeps the two directions honest: a studio-shaped bundle taken forward through the recipe and then
	// back again must arrive with the same content. Any drift between the forward and reverse reads shows up here — which is
	// the whole reason the recipe is modelled as ONE dictionary rather than two translations.
	UQuestImportMapping* M = MakeMapping();
	AddKind(*M, UQuestlineNode_Step::StaticClass(), { TEXT("objective") });
	AddKind(*M, UQuestlineNode_Exit::StaticClass(), { TEXT("finish") });
	AddBinding(*M, TEXT("label"), TEXT("NodeLabel"));

	FQuestDataBundle Bundle;
	FQuestDataTable Content;
	AddRow(Content, TEXT("n_go"),   { { TEXT("graph"), TEXT("root") }, { TEXT("type"), TEXT("objective") }, { TEXT("label"), TEXT("Go There") } });
	AddRow(Content, TEXT("n_exit"), { { TEXT("graph"), TEXT("root") }, { TEXT("type"), TEXT("finish") } });
	Bundle.TablesByType.Add(TEXT("content"), MoveTemp(Content));

	const TMap<FString, FString> Before = FlattenContent(Bundle);

	TArray<FString> Warnings;
	TestTrue(TEXT("Forward mapping accepted"), QuestBundle_ApplyMapping(Bundle, *M, Warnings));
	QuestBundle_ApplyReverseMapping(Bundle, *M, {}, {}, Warnings);

	const TMap<FString, FString> After = FlattenContent(Bundle);
	TestEqual(TEXT("Same number of cells survive the round trip"), After.Num(), Before.Num());
	for (const TPair<FString, FString>& Cell : Before)
	{
		const FString* Got = After.Find(Cell.Key);
		TestTrue(*FString::Printf(TEXT("Cell present after round trip: %s"), *Cell.Key), Got != nullptr);
		if (Got) { TestEqual(*FString::Printf(TEXT("Cell value: %s"), *Cell.Key), *Got, Cell.Value); }
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_RoundTripWiring, "SimpleQuest.Resolver.RoundTrip.Wiring", TestFlags)
bool FQuestResolver_RoundTripWiring::RunTest(const FString& Parameters)
{
	// Wiring authored as a COLUMN becomes edges going forward and must become the same column coming back. This is the exact
	// failure that shipped once by hand: the edges were claimed and removed while the cells were never written, so the
	// relationship vanished with nothing reported. A qualified binding is used so the match needs no node lookup.
	UQuestImportMapping* M = MakeMapping();
	AddKind(*M, UQuestlineNode_Step::StaticClass(), { TEXT("objective") });
	AddKind(*M, UQuestlineNode_Exit::StaticClass(), { TEXT("finish") });

	FQuestWireBinding Wire;
	Wire.SourceColumn = TEXT("on_solved");
	Wire.EdgeVerb = TEXT("outcome");
	Wire.Qualifier = TEXT("SimpleQuest.Outcome.Solved");
	M->WireBindings.Add(MoveTemp(Wire));

	FQuestDataBundle Bundle;
	FQuestDataTable Content;
	AddRow(Content, TEXT("n_go"),   { { TEXT("graph"), TEXT("root") }, { TEXT("type"), TEXT("objective") }, { TEXT("on_solved"), TEXT("n_exit") } });
	AddRow(Content, TEXT("n_exit"), { { TEXT("graph"), TEXT("root") }, { TEXT("type"), TEXT("finish") } });
	Bundle.TablesByType.Add(TEXT("content"), MoveTemp(Content));

	TArray<FString> Warnings;
	TestTrue(TEXT("Forward mapping accepted"), QuestBundle_ApplyMapping(Bundle, *M, Warnings));
	QuestBundle_ApplyWireBindings(Bundle, *M, Warnings);
	TestEqual(TEXT("Wire column became an edge"), Bundle.Edges.Num(), 1);

	QuestBundle_ApplyReverseMapping(Bundle, *M, {}, {}, Warnings);
	TestEqual(TEXT("Edge was consumed back into the column"), Bundle.Edges.Num(), 0);

	const TMap<FString, FString> After = FlattenContent(Bundle);
	const FString* Restored = After.Find(TEXT("n_go/on_solved"));
	TestTrue(TEXT("Wire column restored"), Restored != nullptr);
	if (Restored) { TestEqual(TEXT("Wire target restored"), *Restored, FString(TEXT("n_exit"))); }
	return true;
}

// ── NormalizeDiscriminatorValue: the ONE definition both the panel and the import match through ─────────────────────

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_NormalizeValue, "SimpleQuest.Resolver.NormalizeDiscriminatorValue", TestFlags)
bool FQuestResolver_NormalizeValue::RunTest(const FString& Parameters)
{
	TestEqual(TEXT("Trims surrounding whitespace"), NormalizeDiscriminatorValue(TEXT("  step  ")), FString(TEXT("step")));
	TestEqual(TEXT("Folds case"),                   NormalizeDiscriminatorValue(TEXT("STEP")),      FString(TEXT("step")));
	TestEqual(TEXT("Both together"),                NormalizeDiscriminatorValue(TEXT(" Step ")),    FString(TEXT("step")));
	TestEqual(TEXT("Already normal is unchanged"),  NormalizeDiscriminatorValue(TEXT("step")),      FString(TEXT("step")));
	return true;
}

// ── BuildDiscriminatorClassMap: the shared builder the guard AND the router both read ───────────────────────────────

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_ClassMapSynonyms, "SimpleQuest.Resolver.ClassMap.Synonyms", TestFlags)
bool FQuestResolver_ClassMapSynonyms::RunTest(const FString& Parameters)
{
	// One class answering to two studio words. Both must land, keyed normalized — this is the positive case that keeps the
	// collision test below honest.
	UQuestImportMapping* M = MakeMapping();
	AddKind(*M, UQuestlineNode_Step::StaticClass(), { TEXT("objective"), TEXT("Task") });

	TMap<FString, UClass*> ByValue;
	TArray<FText> Errors;
	TestTrue(TEXT("Clean map builds"), BuildDiscriminatorClassMap(*M, ByValue, Errors));
	TestEqual(TEXT("No errors"), Errors.Num(), 0);
	TestEqual(TEXT("Both synonyms routed"), ByValue.Num(), 2);
	TestTrue(TEXT("Normalized key present"), ByValue.Contains(TEXT("task")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_ClassMapCollision, "SimpleQuest.Resolver.ClassMap.NormalizedCollision", TestFlags)
bool FQuestResolver_ClassMapCollision::RunTest(const FString& Parameters)
{
	// "Step" and " step " normalize identically. Left unchecked one would silently overwrite the other, so the builder must
	// REFUSE rather than pick a winner.
	UQuestImportMapping* M = MakeMapping();
	AddKind(*M, UQuestlineNode_Step::StaticClass(), { TEXT("Step") });
	AddKind(*M, UQuestlineNode_Step::StaticClass(), { TEXT(" step ") });

	TMap<FString, UClass*> ByValue;
	TArray<FText> Errors;
	TestFalse(TEXT("Values that normalize alike build a class map"), BuildDiscriminatorClassMap(*M, ByValue, Errors));
	TestTrue(TEXT("Reported why"), Errors.Num() > 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_ClassMapUnresolvable, "SimpleQuest.Resolver.ClassMap.UnresolvableClass", TestFlags)
bool FQuestResolver_ClassMapUnresolvable::RunTest(const FString& Parameters)
{
	// A value whose class can't resolve would route its rows nowhere. Refuse at authoring time, not at row-routing time.
	UQuestImportMapping* M = MakeMapping();
	FQuestDiscriminatorClass Entry;                       // NodeClass deliberately left null
	Entry.Values.Add(TEXT("objective"));
	M->DiscriminatorClasses.Add(MoveTemp(Entry));

	TMap<FString, UClass*> ByValue;
	TArray<FText> Errors;
	TestFalse(TEXT("A value with no class builds a class map"), BuildDiscriminatorClassMap(*M, ByValue, Errors));
	TestTrue(TEXT("Reported why"), Errors.Num() > 0);
	return true;
}

// ── ValidateMappingAgainstSource: the shared refusal both the panel and the import enforce ──────────────────────────

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_GuardAccepts, "SimpleQuest.Resolver.Guard.AcceptsCleanMapping", TestFlags)
bool FQuestResolver_GuardAccepts::RunTest(const FString& Parameters)
{
	// The positive case. Without it, a guard that refuses EVERYTHING would still pass every test below.
	UQuestImportMapping* M = MakeMapping();
	AddKind(*M, UQuestlineNode_Step::StaticClass(), { TEXT("objective") });
	AddBinding(*M, TEXT("label"), TEXT("NodeLabel"));

	TArray<FText> Errors;
	const bool bOk = ValidateMappingAgainstSource(*M, { TEXT("type"), TEXT("label") }, { TEXT("objective") }, Errors);
	TestTrue(TEXT("Clean mapping accepted"), bOk);
	TestEqual(TEXT("No errors"), Errors.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_GuardUnmappedValue, "SimpleQuest.Resolver.Guard.UnmappedDiscriminatorValue", TestFlags)
bool FQuestResolver_GuardUnmappedValue::RunTest(const FString& Parameters)
{
	// A value present in the SOURCE with no class mapped: its rows would be silently dropped. This is the drift the guard
	// exists for — the "cinematic" case.
	UQuestImportMapping* M = MakeMapping();
	AddKind(*M, UQuestlineNode_Step::StaticClass(), { TEXT("objective") });

	TArray<FText> Errors;
	const bool bOk = ValidateMappingAgainstSource(*M, { TEXT("type") }, { TEXT("objective"), TEXT("cinematic") }, Errors);
	TestFalse(TEXT("A source with an unmapped value validates"), bOk);
	TestTrue(TEXT("Reported why"), Errors.Num() > 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_GuardMissingColumn, "SimpleQuest.Resolver.Guard.BoundColumnAbsent", TestFlags)
bool FQuestResolver_GuardMissingColumn::RunTest(const FString& Parameters)
{
	// A binding naming a column the source doesn't have — the source drifted under a recipe that still looks valid.
	UQuestImportMapping* M = MakeMapping();
	AddKind(*M, UQuestlineNode_Step::StaticClass(), { TEXT("objective") });
	AddBinding(*M, TEXT("headline"), TEXT("NodeLabel"));

	TArray<FText> Errors;
	const bool bOk = ValidateMappingAgainstSource(*M, { TEXT("type"), TEXT("label") }, { TEXT("objective") }, Errors);
	TestFalse(TEXT("A mapping bound to an absent column validates"), bOk);
	TestTrue(TEXT("Reported why"), Errors.Num() > 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_GuardNoneRequire, "SimpleQuest.Resolver.Guard.UnmappedButRequired", TestFlags)
bool FQuestResolver_GuardNoneRequire::RunTest(const FString& Parameters)
{
	// Require means "refuse if the source has no value" — but an unmapped binding has no column to take a value FROM, so the
	// pair is self-contradictory and can never be satisfied.
	UQuestImportMapping* M = MakeMapping();
	AddKind(*M, UQuestlineNode_Step::StaticClass(), { TEXT("objective") });
	AddBinding(*M, nullptr, TEXT("NodeLabel"), EQuestAbsentFieldPolicy::Require);   // SourceColumn left None

	TArray<FText> Errors;
	const bool bOk = ValidateMappingAgainstSource(*M, { TEXT("type") }, { TEXT("objective") }, Errors);
	TestFalse(TEXT("An unmapped Require binding validates"), bOk);
	TestTrue(TEXT("Reported why"), Errors.Num() > 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_GuardDoubleDutyAdvises, "SimpleQuest.Resolver.Guard.DiscriminatorAlsoBoundIsAdvisory", TestFlags)
bool FQuestResolver_GuardDoubleDutyAdvises::RunTest(const FString& Parameters)
{
	// Binding the discriminator column to a property is legal — routing reads the column independently, so nothing is
	// corrupted — but unusual enough to surface. It must WARN and still ACCEPT: this pins the warn-don't-block decision so a
	// later change can't quietly promote it to a refusal.
	UQuestImportMapping* M = MakeMapping();
	AddKind(*M, UQuestlineNode_Step::StaticClass(), { TEXT("objective") });
	AddBinding(*M, TEXT("type"), TEXT("NodeLabel"));

	TArray<FText> Errors;
	TArray<FText> Warnings;
	const bool bOk = ValidateMappingAgainstSource(*M, { TEXT("type") }, { TEXT("objective") }, Errors, &Warnings);
	TestTrue(TEXT("Still accepted"), bOk);
	TestEqual(TEXT("Not an error"), Errors.Num(), 0);
	TestTrue(TEXT("Advised"), Warnings.Num() > 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_RoundTripNestedGraphLevel, "SimpleQuest.Resolver.RoundTrip.NestedGraphLevel", TestFlags)
bool FQuestResolver_RoundTripNestedGraphLevel::RunTest(const FString& Parameters)
{
	// A file the reverse read produces must be readable by the forward read. Nesting is where that can quietly stop being
	// true: rows are addressed by KEY, but the level a row belongs to is named by a SEPARATE cell, and import pairs the two
	// by string equality. Restating one without the other yields a file whose children point at a container that no longer
	// answers to that name — and import drops them without a word rather than failing. Flat fixtures cannot see this.
	UQuestImportMapping* M = MakeMapping();
	AddKind(*M, UQuestlineNode_Step::StaticClass(), { TEXT("objective") });
	AddBinding(*M, TEXT("label"), TEXT("NodeLabel"));

	const FString ContainerGuid = TEXT("4D88DDB0450CAE0BE0549F9F56892550");
	const FString ChildGuid     = TEXT("643F4B0946C4741C952AACB8AC82550B");

	// The canonical shape the exporter produces: GUID keys, and a child whose level is its container's GUID.
	FQuestDataBundle Bundle;
	FQuestDataTable Content;
	AddRow(Content, *ContainerGuid, { { TEXT("graph"), TEXT("root") },       { TEXT("class"), TEXT("QuestlineNode_Quest") } });
	AddRow(Content, *ChildGuid,     { { TEXT("graph"), *ContainerGuid },     { TEXT("class"), TEXT("QuestlineNode_Step") },
	                                  { TEXT("NodeLabel"), TEXT("Go There") } });
	Bundle.TablesByType.Add(TEXT("content"), MoveTemp(Content));

	// What import recorded on the nodes: both came from a studio source, so both carry their original key.
	TMap<FString, FString> SourceKeyByGuid;
	SourceKeyByGuid.Add(ContainerGuid, TEXT("chapter_1"));
	SourceKeyByGuid.Add(ChildGuid,     TEXT("c1_step"));

	TArray<FString> Warnings;
	QuestBundle_ApplyReverseMapping(Bundle, *M, SourceKeyByGuid, {}, Warnings);

	auto FindRow = [&Bundle](const FString& Key) -> const FQuestDataRow*
	{
		for (const TPair<FString, FQuestDataTable>& Table : Bundle.TablesByType)
		{
			for (const FQuestDataRow& Row : Table.Value.Rows) { if (Row.Key == Key) return &Row; }
		}
		return nullptr;
	};

	const FQuestDataRow* Child = FindRow(TEXT("c1_step"));
	TestNotNull(TEXT("Child row was restated to the studio key"), Child);
	if (Child)
	{
		// The defect: the key becomes 'c1_step' while the level stays the container's GUID.
		TestEqual(TEXT("Child's level is restated to the container's studio key"), Child->Get(TEXT("graph")), FString(TEXT("chapter_1")));
	}
	TestNotNull(TEXT("Container row was restated to the studio key"), FindRow(TEXT("chapter_1")));

	// The property that actually matters, stated directly: every level a row names must be a level some row declares,
	// or the forward read cannot pair them. Checking the invariant rather than only the one cell keeps this test honest
	// if the restatement is ever moved or reimplemented.
	for (const TPair<FString, FQuestDataTable>& Table : Bundle.TablesByType)
	{
		if (Table.Key == TEXT("questline_graph")) continue;
		for (const FQuestDataRow& Row : Table.Value.Rows)
		{
			const FString Level = Row.Get(TEXT("graph"));
			if (Level.IsEmpty() || Level == TEXT("root")) continue;
			TestNotNull(*FString::Printf(TEXT("Level '%s' named by row '%s' is declared by some row"), *Level, *Row.Key), FindRow(Level));
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagCellRejectsForeignStruct, "SimpleQuest.Resolver.RestoreCell.TagCellRejectsForeignStruct", TestFlags)
bool FQuestResolver_TagCellRejectsForeignStruct::RunTest(const FString& Parameters)
{
	// A cell's Kind and its destination are paired by NAME alone: a mapping binds any column onto any property, and a source
	// column reaches a property just by spelling its name. So a tag-shaped value CAN arrive at a struct that is not a tag, and
	// "it is a struct" does not justify the cast — an FGameplayTagContainer is twice the size of an FGuid, so restoring one
	// over the other writes past the value. Callers that restore onto an exactly-sized allocation make that a heap overflow.
	//
	// The destination is backed by ZEROED slack rather than a poison pattern, because an assignment READS its destination
	// before writing: zeroes read as a well-formed empty container, so the unguarded write is well-defined and the failure is
	// an assertion. Any non-zero byte pattern there would instead be read as a live allocator pointer and freed.
	FProperty* GuidProp = UQuestlineNodeBase::StaticClass()->FindPropertyByName(TEXT("QuestGuid"));
	TestNotNull(TEXT("QuestGuid property resolved"), GuidProp);
	if (!GuidProp) { return false; }

	// The refusal is supposed to be LOUD, so declare the warning rather than tolerating it: this both keeps the run clean
	// and asserts the guard reported itself. A silent refusal would be a different bug, and this catches it.
	AddExpectedMessagePlain(TEXT("a tag-container value was bound to 'QuestGuid'"), ELogVerbosity::Warning);

	const FGameplayTag TestTag = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"), /*ErrorIfNotFound*/ false);
	TestTrue(TEXT("Test tag resolved (an empty container would write nothing observable)"), TestTag.IsValid());
	if (!TestTag.IsValid()) { return false; }

	const int32 ValueBytes = GuidProp->GetSize();
	const int32 SlackBytes = sizeof(FGameplayTagContainer) + 64;

	TArray<uint8> Buffer;
	Buffer.SetNumZeroed(ValueBytes + SlackBytes);
	void* ValuePtr = Buffer.GetData();
	GuidProp->InitializeValue(ValuePtr);

	FQuestDataValue Cell;
	Cell.Kind = EQuestDataValueKind::TagContainer;
	Cell.TagContainer.AddTag(TestTag);

	// The RETURN is now the contract, not just the absence of a write. Before RestoreQuestCell reported failure, a caller
	// could refuse a value, dirty the package and count it as a change that happened - and the assertions below could
	// not tell that apart from a clean refusal, because both leave the bytes alone.
	const bool bWrote = RestoreQuestCell(GuidProp, ValuePtr, Cell);
	TestFalse(TEXT("A refused restore reports that it wrote"), bWrote);

	// Nothing may be written beyond the destination property's own footprint.
	bool bSlackClean = true;
	for (int32 Idx = ValueBytes; Idx < Buffer.Num(); ++Idx)
	{
		if (Buffer[Idx] != 0) { bSlackClean = false; break; }
	}
	TestTrue(TEXT("A tag-container cell aimed at a non-tag struct wrote nothing past the value"), bSlackClean);
	TestFalse(TEXT("The non-tag struct's own bytes were overwritten"), static_cast<FGuid*>(ValuePtr)->IsValid());
	if (bSlackClean)
	{
		GuidProp->DestroyValue(ValuePtr);
	}
	else
	{
		// An unguarded write left a live container straddling the value; release what it allocated rather than leaking it.
		static_cast<FGameplayTagContainer*>(ValuePtr)->~FGameplayTagContainer();
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_ReattachSilenceIsNotEmptiness, "SimpleQuest.Resolver.Reattach.SilenceIsNotEmptiness", TestFlags)
bool FQuestResolver_ReattachSilenceIsNotEmptiness::RunTest(const FString& Parameters)
{
	// The destructive reading of an unmentioned property. Restoring onto an owner that already holds authored children must
	// not treat "the source never mentioned this" as "the source wants this empty" — those are different statements, and only
	// one of them is in the data. This is latent while every owner is freshly constructed, and becomes real the moment a
	// restore targets an asset that already exists.
	UQuestlineNode_Reward* Owner = NewObject<UQuestlineNode_Reward>(GetTransientPackage());
	Owner->Rewards.Add(NewObject<UXPReward>(Owner));
	TestEqual(TEXT("Owner starts with one authored reward"), Owner->Rewards.Num(), 1);

	FQuestDataBundle Bundle;   // says nothing about this owner at all
	TSet<FString> Consumed;
	TArray<FString> Warnings;
	ReattachQuestInstancedChildren(Owner, TEXT("n_reward"), Bundle, Consumed, Warnings);

	TestEqual(TEXT("A source that never mentions the property leaves its children alone"), Owner->Rewards.Num(), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_ReattachDeclaredChildrenStillRebuild, "SimpleQuest.Resolver.Reattach.DeclaredChildrenRebuild", TestFlags)
bool FQuestResolver_ReattachDeclaredChildrenStillRebuild::RunTest(const FString& Parameters)
{
	// The other half, and the reason the preserve rule is trustworthy: a guard that skipped too eagerly would make the test
	// above pass by disabling reattachment entirely. A source that DOES declare children must still replace the contents.
	UQuestlineNode_Reward* Owner = NewObject<UQuestlineNode_Reward>(GetTransientPackage());
	UXPReward* Original = NewObject<UXPReward>(Owner);
	Owner->Rewards.Add(Original);

	FQuestDataBundle Bundle;
	FQuestDataTable Children;
	AddRow(Children, TEXT("n_reward/Rewards[0]"), { { TEXT("class"), TEXT("XPReward") } });
	Bundle.TablesByType.Add(TEXT("xp_reward"), MoveTemp(Children));

	TSet<FString> Consumed;
	TArray<FString> Warnings;
	ReattachQuestInstancedChildren(Owner, TEXT("n_reward"), Bundle, Consumed, Warnings);

	TestEqual(TEXT("Declared children rebuild the container"), Owner->Rewards.Num(), 1);
	if (Owner->Rewards.Num() == 1)
	{
		TestNotEqual(TEXT("The declared child replaced the existing instance"), Owner->Rewards[0].Get(), static_cast<UQuestRewardBase*>(Original));
		TestTrue(TEXT("The rebuilt child has the declared class"), Owner->Rewards[0] && Owner->Rewards[0]->IsA<UXPReward>());
	}
	TestTrue(TEXT("The child row was consumed"), Consumed.Contains(TEXT("n_reward/Rewards[0]")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_RoundTripInstancedChildKeys, "SimpleQuest.Resolver.RoundTrip.InstancedChildKeys", TestFlags)
bool FQuestResolver_RoundTripInstancedChildKeys::RunTest(const FString& Parameters)
{
	// The same partial-restatement shape as nested levels, one layer down. A row's KEY and everything that REFERS to that key
	// have to move into the studio's vocabulary together. An instanced child is referred to twice — by the owner segment of
	// its own key, and by the contains edge that reaches it — so restating only the owner's row splits both.
	UQuestImportMapping* M = MakeMapping();
	AddKind(*M, UQuestlineNode_Reward::StaticClass(), { TEXT("loot") });

	const FString OwnerGuid = TEXT("4D88DDB0450CAE0BE0549F9F56892550");
	const FString ChildKey  = OwnerGuid + TEXT("/Rewards[0]");

	FQuestDataBundle Bundle;
	FQuestDataTable Content;
	AddRow(Content, *OwnerGuid, { { TEXT("graph"), TEXT("root") }, { TEXT("class"), TEXT("QuestlineNode_Reward") } });
	Bundle.TablesByType.Add(TEXT("content"), MoveTemp(Content));

	FQuestDataTable Children;
	AddRow(Children, *ChildKey, { { TEXT("class"), TEXT("XPReward") } });
	Bundle.TablesByType.Add(TEXT("xp_reward"), MoveTemp(Children));

	Bundle.Edges.Add({ OwnerGuid, TEXT("contains(Rewards[0])"), ChildKey });

	TMap<FString, FString> SourceKeyByGuid;
	SourceKeyByGuid.Add(OwnerGuid, TEXT("give_loot"));

	TArray<FString> Warnings;
	QuestBundle_ApplyReverseMapping(Bundle, *M, SourceKeyByGuid, {}, Warnings);

	auto FindRow = [&Bundle](const FString& Key) -> const FQuestDataRow*
	{
		for (const TPair<FString, FQuestDataTable>& Table : Bundle.TablesByType)
		{
			for (const FQuestDataRow& Row : Table.Value.Rows) { if (Row.Key == Key) return &Row; }
		}
		return nullptr;
	};

	TestNotNull(TEXT("The owner row was restated to the studio key"), FindRow(TEXT("give_loot")));
	TestNotNull(TEXT("The child key's owner segment followed it"), FindRow(TEXT("give_loot/Rewards[0]")));

	// A child row is ours, not theirs — it must not be collapsed into the content file the studio authored.
	const FQuestDataTable* ContentTable = Bundle.TablesByType.Find(TEXT("content"));
	TestNotNull(TEXT("A content table exists"), ContentTable);
	if (ContentTable)
	{
		bool bChildLeaked = false;
		for (const FQuestDataRow& Row : ContentTable->Rows) { if (Row.Key.Contains(TEXT("/"))) { bChildLeaked = true; break; } }
		TestFalse(TEXT("A child row leaked into the studio's content table"), bChildLeaked);
	}

	// The invariant, stated directly: every edge endpoint must name a row that exists. This is what actually breaks on a
	// partial restatement, and it keeps the test honest if the mechanism is ever moved or reimplemented.
	for (const FQuestDataEdge& Edge : Bundle.Edges)
	{
		TestNotNull(*FString::Printf(TEXT("Edge from-endpoint '%s' names a row"), *Edge.From), FindRow(Edge.From));
		TestNotNull(*FString::Printf(TEXT("Edge to-endpoint '%s' names a row"), *Edge.To), FindRow(Edge.To));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_BlankColumnIsDeclared, "SimpleQuest.Resolver.Read.BlankColumnIsDeclared", TestFlags)
bool FQuestResolver_BlankColumnIsDeclared::RunTest(const FString& Parameters)
{
	// The distinction the whole absent-field question rests on. A column the source DECLARES and leaves blank is a positive
	// statement — "this field is at its default" — while a column the source never had is silence. Dropping blank cells at the
	// read arm collapses the two, so nothing downstream can tell a designer CLEARING a field from a narrow source that never
	// mentioned it. The declaration has to ride on the ROW, because that is the only thing every later transform carries.
	const FString TempDir = FPaths::ProjectIntermediateDir() / TEXT("QuestResolverTests") / TEXT("BlankColumnIsDeclared");
	IFileManager::Get().DeleteDirectory(*TempDir, /*RequireExists*/ false, /*Tree*/ true);
	IFileManager::Get().MakeDirectory(*TempDir, /*Tree*/ true);

	// The header declares NodeLabel and the second row leaves it blank. Nothing declares Description at all.
	const FString Tsv =
		TEXT("key\tgraph\tclass\tNodeLabel\n")
		TEXT("n_a\troot\tQuestlineNode_Step\tGo There\n")
		TEXT("n_b\troot\tQuestlineNode_Step\t\n");
	TestTrue(TEXT("Fixture written"),
		FFileHelper::SaveStringToFile(Tsv, *(TempDir / TEXT("content.tsv")), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM));

	FQuestDataBundle Bundle;
	FTsvQuestDataFormat Format;
	TMap<FString, FString> Files;
	FString GatherError;
	TestTrue(TEXT("Fixture gathered"), QuestDataFormatIO::ReadFilesFromFolder(TempDir, Format.FileExtension(), Files, GatherError));
	TestTrue(TEXT("Fixture read"), Format.ReadBundle(Files, Bundle));

	const FQuestDataTable* Content = Bundle.TablesByType.Find(TEXT("content"));
	TestNotNull(TEXT("Content table parsed"), Content);
	if (Content)
	{
		const FQuestDataRow* Blank = nullptr;
		const FQuestDataRow* Filled = nullptr;
		for (const FQuestDataRow& Row : Content->Rows)
		{
			if (Row.Key == TEXT("n_b")) { Blank = &Row; }
			if (Row.Key == TEXT("n_a")) { Filled = &Row; }
		}
		TestNotNull(TEXT("Blank-cell row parsed"), Blank);
		TestNotNull(TEXT("Filled-cell row parsed"), Filled);

		if (Filled)
		{
			// Regression guard: a column that carries a value must still arrive exactly as it did before.
			const FQuestDataValue* V = Filled->Cells.Find(TEXT("NodeLabel"));
			TestNotNull(TEXT("A populated column still produces a cell"), V);
			if (V) { TestEqual(TEXT("Its value survives"), V->StringForm, FString(TEXT("Go There"))); }
		}
		if (Blank)
		{
			const FQuestDataValue* V = Blank->Cells.Find(TEXT("NodeLabel"));
			TestNotNull(TEXT("A declared-but-blank column produces a cell"), V);
			if (V) { TestTrue(TEXT("That cell is Empty-kinded"), V->Kind == EQuestDataValueKind::Empty); }

			// The other half, and the reason this is not just "always add a cell": silence must stay silence.
			TestFalse(TEXT("An undeclared column produces a cell"), Blank->Cells.Contains(TEXT("Description")));
		}
	}

	IFileManager::Get().DeleteDirectory(*TempDir, /*RequireExists*/ false, /*Tree*/ true);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_BlankGateColumnsAreSilent, "SimpleQuest.Resolver.Read.BlankGateColumnsAreSilent", TestFlags)
bool FQuestResolver_BlankGateColumnsAreSilent::RunTest(const FString& Parameters)
{
	// A rectangular source declares every gate column it uses ANYWHERE, so a row that uses one leaves the others blank — that
	// is the ordinary shape, not an authoring error. Once a declared-but-blank column carries a cell, the convention scan
	// starts finding those blanks, and the conflict branch runs BEFORE the operand check: without a guard at the lookup, a row
	// legitimately gated by one convention gets accused of double-declaring a prerequisite it never wrote.
	const FString TempDir = FPaths::ProjectIntermediateDir() / TEXT("QuestResolverTests") / TEXT("BlankGateColumns");
	IFileManager::Get().DeleteDirectory(*TempDir, /*RequireExists*/ false, /*Tree*/ true);
	IFileManager::Get().MakeDirectory(*TempDir, /*Tree*/ true);

	const FString Tsv =
		TEXT("key\tgraph\tclass\tunlock_after\tunlock_any\tunlock_unless\n")
		TEXT("n_a\troot\tQuestlineNode_Step\t\t\t\n")
		TEXT("n_b\troot\tQuestlineNode_Step\t\t\t\n")
		TEXT("n_x\troot\tQuestlineNode_Step\t(n_a,n_b)\t\t\n")
		TEXT("n_y\troot\tQuestlineNode_Step\t\t(n_a,n_b)\t\n")
		TEXT("n_z\troot\tQuestlineNode_Step\t\t\tn_a\n");
	TestTrue(TEXT("Fixture written"),
		FFileHelper::SaveStringToFile(Tsv, *(TempDir / TEXT("content.tsv")), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM));

	FQuestDataBundle Bundle;
	FTsvQuestDataFormat Format;
	TMap<FString, FString> Files;
	FString GatherError;
	TestTrue(TEXT("Fixture gathered"), QuestDataFormatIO::ReadFilesFromFolder(TempDir, Format.FileExtension(), Files, GatherError));
	TestTrue(TEXT("Fixture read"), Format.ReadBundle(Files, Bundle));

	auto CountRows = [&Bundle]()
	{
		int32 N = 0;
		for (const TPair<FString, FQuestDataTable>& Table : Bundle.TablesByType) { N += Table.Value.Rows.Num(); }
		return N;
	};
	const int32 RowsBefore = CountRows();

	TArray<FString> Warnings;
	ApplyQuestFlowConventions(Bundle, Warnings);

	// The regression: one gate per row, three rows gated, and NOTHING to say about the blanks.
	for (const FString& W : Warnings) { AddInfo(FString::Printf(TEXT("unexpected warning: %s"), *W)); }
	TestEqual(TEXT("A blank gate column produces no warning"), Warnings.Num(), 0);
	TestEqual(TEXT("One combinator synthesized per gated row"), CountRows(), RowsBefore + 3);

	// The gate columns are studio vocabulary, never properties — they must be stripped whether used or blank.
	for (const TPair<FString, FQuestDataTable>& Table : Bundle.TablesByType)
	{
		for (const FQuestDataRow& Row : Table.Value.Rows)
		{
			TestFalse(*FString::Printf(TEXT("row '%s' still has an unlock_after cell"), *Row.Key), Row.Cells.Contains(TEXT("unlock_after")));
			TestFalse(*FString::Printf(TEXT("row '%s' still has an unlock_any cell"), *Row.Key), Row.Cells.Contains(TEXT("unlock_any")));
			TestFalse(*FString::Printf(TEXT("row '%s' still has an unlock_unless cell"), *Row.Key), Row.Cells.Contains(TEXT("unlock_unless")));
		}
	}

	IFileManager::Get().DeleteDirectory(*TempDir, /*RequireExists*/ false, /*Tree*/ true);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_KeyHeaderSurvivesAWrite, "SimpleQuest.Resolver.Write.KeyHeaderSurvives", TestFlags)
bool FQuestResolver_KeyHeaderSurvivesAWrite::RunTest(const FString& Parameters)
{
	// A studio calls its key column what it likes, and the parse used to consume that name and throw it away - so a bundle
	// knew what its keys WERE but not what they were CALLED. Asserted at the PROVIDER, because no production path reaches
	// the live arm: every export builds its tables from the graph, so the writer always takes the fallback. That is exactly
	// why it is pinned here rather than left for whoever adds the first read-to-write path to discover.
	const FString ReadDir  = FPaths::ProjectIntermediateDir() / TEXT("QuestResolverTests") / TEXT("KeyHeaderSurvives_In");
	const FString WriteDir = FPaths::ProjectIntermediateDir() / TEXT("QuestResolverTests") / TEXT("KeyHeaderSurvives_Out");
	for (const FString& Dir : { ReadDir, WriteDir })
	{
		IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
		IFileManager::Get().MakeDirectory(*Dir, /*Tree*/ true);
	}

	const FString Tsv =
		TEXT("quest_id\tgraph\tclass\tNodeLabel\n")
		TEXT("n_a\troot\tQuestlineNode_Step\tGo There\n");
	TestTrue(TEXT("Fixture written"),
		FFileHelper::SaveStringToFile(Tsv, *(ReadDir / TEXT("content.tsv")), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM));

	FTsvQuestDataFormat Format;
	FQuestDataBundle Bundle;
	TMap<FString, FString> ReadFiles;
	FString ReadGatherError;
	TestTrue(TEXT("Fixture gathered"), QuestDataFormatIO::ReadFilesFromFolder(ReadDir, Format.FileExtension(), ReadFiles, ReadGatherError));
	TestTrue(TEXT("Fixture read"), Format.ReadBundle(ReadFiles, Bundle));

	if (const FQuestDataTable* Content = Bundle.TablesByType.Find(TEXT("content")))
	{
		// Two different questions about one header, and the answer to each must not contaminate the other: the name is
		// recorded, and it stays OUT of the bindable columns because a key cannot bind to a property.
		TestEqual(TEXT("The key column's name survives the parse"), Content->KeyColumn, FString(TEXT("quest_id")));
		TestFalse(TEXT("The key column joins the bindable columns"), Content->Columns.Contains(TEXT("quest_id")));
	}
	else
	{
		AddError(TEXT("Content table did not parse"));
		return false;
	}

	// THE LIVE ARM: a table that knows its key's name writes that name back.
	TMap<FString, FString> WrittenFiles;
	FString WriteError;
	TestTrue(TEXT("Read bundle serialized"), Format.WriteBundle(Bundle, WrittenFiles));
	TestTrue(TEXT("Read bundle written"), QuestDataFormatIO::WriteFilesToFolder(WrittenFiles, WriteDir, WriteError));
	FString ReadBack;
	TestTrue(TEXT("Written file loaded"), FFileHelper::LoadFileToString(ReadBack, *(WriteDir / TEXT("content.tsv"))));
	TArray<FString> ReadBackLines;
	ReadBack.ParseIntoArrayLines(ReadBackLines, /*CullEmpty*/ false);
	TestTrue(TEXT("The written file has a header"), ReadBackLines.Num() > 0);
	if (ReadBackLines.Num() > 0)
	{
		TestTrue(TEXT("The studio's key header comes back out, not ours"), ReadBackLines[0].StartsWith(TEXT("quest_id\t")));
	}

	// THE INERT ARM, and the one that matters more today: a table BUILT rather than read carries no name and must still
	// write "key". Every current export takes this path, so getting it wrong would change output nobody asked to change.
	FQuestDataBundle Built;
	FQuestDataTable& BuiltTable = Built.TablesByType.Add(TEXT("content"));
	BuiltTable.Columns = { TEXT("graph"), TEXT("class") };
	FQuestDataRow BuiltRow;
	BuiltRow.Key = TEXT("n_a");
	BuiltRow.Cells.Add(TEXT("graph"), FQuestDataValue::MakeString(TEXT("root")));
	BuiltRow.Cells.Add(TEXT("class"), FQuestDataValue::MakeString(TEXT("QuestlineNode_Step")));
	BuiltTable.Rows.Add(MoveTemp(BuiltRow));

	IFileManager::Get().DeleteDirectory(*WriteDir, /*RequireExists*/ false, /*Tree*/ true);
	IFileManager::Get().MakeDirectory(*WriteDir, /*Tree*/ true);
	TMap<FString, FString> BuiltFiles;
	FString BuiltWriteError;
	TestTrue(TEXT("Built bundle serialized"), Format.WriteBundle(Built, BuiltFiles));
	TestTrue(TEXT("Built bundle written"), QuestDataFormatIO::WriteFilesToFolder(BuiltFiles, WriteDir, BuiltWriteError));
	FString BuiltBack;
	TestTrue(TEXT("Built file loaded"), FFileHelper::LoadFileToString(BuiltBack, *(WriteDir / TEXT("content.tsv"))));
	TArray<FString> BuiltLines;
	BuiltBack.ParseIntoArrayLines(BuiltLines, /*CullEmpty*/ false);
	if (BuiltLines.Num() > 0)
	{
		TestTrue(TEXT("A table carrying no key name still writes 'key'"), BuiltLines[0].StartsWith(TEXT("key\t")));
	}

	IFileManager::Get().DeleteDirectory(*ReadDir,  /*RequireExists*/ false, /*Tree*/ true);
	IFileManager::Get().DeleteDirectory(*WriteDir, /*RequireExists*/ false, /*Tree*/ true);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_NodeKeyIndexAnswersToBothNames, "SimpleQuest.Resolver.Identity.BothNames", TestFlags)
bool FQuestResolver_NodeKeyIndexAnswersToBothNames::RunTest(const FString& Parameters)
{
	// A node has two legitimate names, and which one a source uses is a fact about the SOURCE, not the node: a canonical
	// export writes GUID keys for everything, a studio's own file writes its semantic keys. Indexing under one name only
	// makes the other source read as a wholesale rewrite of an asset it actually matches exactly.
	const FString GuidA = TEXT("4D88DDB0450CAE0BE0549F9F56892550");
	const FString GuidB = TEXT("643F4B0946C4741C952AACB8AC82550B");

	TMap<FString, FString> SourceKeyByGuid;
	SourceKeyByGuid.Add(GuidA, TEXT("kill_boss"));   // imported from a studio source
	// GuidB carries no studio key — it was authored in the editor.

	TMap<FString, FString> GuidByKey;
	TArray<FString> Ambiguous;
	BuildQuestNodeKeyIndex(SourceKeyByGuid, { GuidA, GuidB }, GuidByKey, Ambiguous);

	TestEqual(TEXT("No ambiguity in the clean case"), Ambiguous.Num(), 0);
	TestEqual(TEXT("A studio-keyed node answers to its semantic key"), GuidByKey.FindRef(TEXT("kill_boss")), GuidA);
	TestEqual(TEXT("...and still answers to its GUID"), GuidByKey.FindRef(GuidA), GuidA);
	TestEqual(TEXT("An editor-authored node answers to its GUID"), GuidByKey.FindRef(GuidB), GuidB);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_NodeKeyIndexRefusesAmbiguity, "SimpleQuest.Resolver.Identity.RefusesAmbiguity", TestFlags)
bool FQuestResolver_NodeKeyIndexRefusesAmbiguity::RunTest(const FString& Parameters)
{
	// Nothing clears ImportSourceKey on paste, so duplicating an imported node leaves two nodes answering to one name.
	// Picking a winner by hash order would plan an edit to one copy and a deletion of the other, chosen by nothing the
	// designer can see. Both claimants must leave the index so the caller can refuse that key specifically.
	const FString GuidA = TEXT("4D88DDB0450CAE0BE0549F9F56892550");
	const FString GuidB = TEXT("643F4B0946C4741C952AACB8AC82550B");

	TMap<FString, FString> SourceKeyByGuid;
	SourceKeyByGuid.Add(GuidA, TEXT("kill_boss"));
	SourceKeyByGuid.Add(GuidB, TEXT("kill_boss"));   // the pasted copy kept the original's provenance

	TMap<FString, FString> GuidByKey;
	TArray<FString> Ambiguous;
	BuildQuestNodeKeyIndex(SourceKeyByGuid, { GuidA, GuidB }, GuidByKey, Ambiguous);

	TestTrue(TEXT("The contested key is reported"), Ambiguous.Contains(TEXT("kill_boss")));
	TestFalse(TEXT("The contested key resolves to a node"), GuidByKey.Contains(TEXT("kill_boss")));
	// The GUIDs are still unambiguous, so a GUID-keyed source can still address either node precisely.
	TestEqual(TEXT("Each node still answers to its own GUID"), GuidByKey.FindRef(GuidA), GuidA);
	TestEqual(TEXT("...both of them"), GuidByKey.FindRef(GuidB), GuidB);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_LevelResolvesToOneNamespace, "SimpleQuest.Resolver.Identity.LevelNamespace", TestFlags)
bool FQuestResolver_LevelResolvesToOneNamespace::RunTest(const FString& Parameters)
{
	// A level is spelled differently depending on who wrote it: our export names an inner level by the container's GUID, a
	// studio's source names it by their own key. Comparing those raw reports "needs rebuilding" for nodes that never moved.
	const FString ContainerGuid = TEXT("4D88DDB0450CAE0BE0549F9F56892550");

	TMap<FString, FString> SourceKeyByGuid;
	SourceKeyByGuid.Add(ContainerGuid, TEXT("chapter_1"));

	TMap<FString, FString> GuidByKey;
	TArray<FString> Ambiguous;
	BuildQuestNodeKeyIndex(SourceKeyByGuid, { ContainerGuid }, GuidByKey, Ambiguous);

	TestEqual(TEXT("The studio spelling resolves to the container"), ResolveQuestLevelToGuid(TEXT("chapter_1"), GuidByKey), ContainerGuid);
	TestEqual(TEXT("Our spelling resolves to the same container"), ResolveQuestLevelToGuid(ContainerGuid, GuidByKey), ContainerGuid);
	TestEqual(TEXT("The top level is its own name"), ResolveQuestLevelToGuid(TEXT("root"), GuidByKey), FString(TEXT("root")));
	// A level naming nothing we know passes through, so a caller can tell "unreachable" from "root".
	TestEqual(TEXT("An unknown level passes through"), ResolveQuestLevelToGuid(TEXT("nope"), GuidByKey), FString(TEXT("nope")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_ScratchSeedIsTheAbsentPolicy, "SimpleQuest.Resolver.Compare.ScratchSeed", TestFlags)
bool FQuestResolver_ScratchSeedIsTheAbsentPolicy::RunTest(const FString& Parameters)
{
	// The plan's contract is to SIMULATE the apply, and the apply starts from the property's live value — so the simulation
	// must too. RestoreQuestCell deliberately leaves some cells unwritten (an Empty one above all), and whatever the scratch was
	// seeded with is what survives that. Seeding from zero therefore reports a change to nothing-in-particular for every
	// declared-but-blank column. Seeding from the current value makes an absent cell mean "leave it alone" — which is
	// precisely Preserve, and seeding from the class default instead would be Reset. The seed IS the policy.
	UQuestlineNode_Exit* Node = NewObject<UQuestlineNode_Exit>(GetTransientPackage());
	FProperty* Prop = UQuestlineNode_Exit::StaticClass()->FindPropertyByName(TEXT("OutcomeTag"));
	TestNotNull(TEXT("OutcomeTag property resolved"), Prop);
	if (!Prop) { return false; }

	void* Live = Prop->ContainerPtrToValuePtr<void>(Node);
	Prop->ImportText_Direct(TEXT("(TagName=\"SimpleQuest.Outcome.Solved\")"), Live, nullptr, PPF_None);

	// An EMPTY cell says nothing, so the property keeps what it had.
	FQuestDataValue Blank;   // Kind::Empty
	const FQuestDataValue Preserved = TypeQuestCellLikeProperty(Prop, Blank, Live);
	TestEqual(TEXT("An empty cell preserves the property's current value"), Preserved.Tag.ToString(),
		FString(TEXT("SimpleQuest.Outcome.Solved")));

	// A populated cell overrides it, seed or no seed — otherwise the seed would swallow real edits.
	const FQuestDataValue Populated = FQuestDataValue::MakeString(TEXT("(TagName=\"SimpleQuest.Outcome.Triumph\")"));
	const FQuestDataValue Overridden = TypeQuestCellLikeProperty(Prop, Populated, Live);
	TestEqual(TEXT("A populated cell still overrides the seed"), Overridden.Tag.ToString(),
		FString(TEXT("SimpleQuest.Outcome.Triumph")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_SelfRowIsPlanned, "SimpleQuest.Resolver.Plan.SelfRow", TestFlags)
bool FQuestResolver_SelfRowIsPlanned::RunTest(const FString& Parameters)
{
	// The questline's OWN properties are authored data like any node's, and a re-import writes them. A plan that describes
	// only nodes tells a designer their questline is unchanged while a re-import is about to rename it.
	UQuestlineGraph* Graph = NewObject<UQuestlineGraph>(GetTransientPackage());
	FProperty* IdProp = UQuestlineGraph::StaticClass()->FindPropertyByName(TEXT("QuestlineID"));
	TestNotNull(TEXT("QuestlineID property resolved"), IdProp);
	if (!IdProp) { return false; }
	IdProp->ImportText_Direct(TEXT("Authored"), IdProp->ContainerPtrToValuePtr<void>(Graph), nullptr, PPF_None);

	FQuestDataBundle Bundle;
	FQuestDataTable Self;
	AddRow(Self, TEXT("whatever"), { { TEXT("class"), TEXT("QuestlineGraph") }, { TEXT("QuestlineID"), TEXT("Renamed") } });
	Bundle.TablesByType.Add(TEXT("questline_graph"), MoveTemp(Self));

	const TMap<FString, const FQuestDataRow*> NoNodes;
	FQuestInPlacePlan Plan;
	PlanQuestInPlace(*Graph, Bundle, NoNodes, {}, Plan);

	const FQuestNodePlanEntry* SelfEntry = nullptr;
	for (const FQuestNodePlanEntry& E : Plan.Entries) { if (E.bIsQuestlineSelf) { SelfEntry = &E; break; } }
	TestNotNull(TEXT("The questline itself is planned"), SelfEntry);
	if (SelfEntry)
	{
		TestEqual(TEXT("Its changed property is reported"), SelfEntry->Changes.Num(), 1);
		if (SelfEntry->Changes.Num() == 1)
		{
			TestEqual(TEXT("...and it is QuestlineID"), SelfEntry->Changes[0].Property, FString(TEXT("QuestlineID")));
			TestEqual(TEXT("...reading the incoming value"), SelfEntry->Changes[0].IncomingText, FString(TEXT("Renamed")));
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_SynthesizedSelfRowAssertsNothing, "SimpleQuest.Resolver.Plan.SynthesizedSelfRow", TestFlags)
bool FQuestResolver_SynthesizedSelfRowAssertsNothing::RunTest(const FString& Parameters)
{
	// A DataTable has no self row at all, so one is FABRICATED to satisfy the "exactly one questline row" rule, stamped with
	// the table's asset name. That name is ours. Diffing it would let a source that never described the questline rename it —
	// and on a re-import the designer's authored identity would quietly become a filename.
	UQuestlineGraph* Graph = NewObject<UQuestlineGraph>(GetTransientPackage());
	FProperty* IdProp = UQuestlineGraph::StaticClass()->FindPropertyByName(TEXT("QuestlineID"));
	if (!IdProp) { return false; }
	IdProp->ImportText_Direct(TEXT("Authored"), IdProp->ContainerPtrToValuePtr<void>(Graph), nullptr, PPF_None);

	FQuestDataBundle Bundle;
	FQuestDataTable Self;
	AddRow(Self, TEXT("DT_Rewards"), { { TEXT("class"), TEXT("QuestlineGraph") }, { TEXT("QuestlineID"), TEXT("DT_Rewards") } });
	Bundle.TablesByType.Add(TEXT("questline_graph"), MoveTemp(Self));
	Bundle.bSelfRowSynthesized = true;   // the read arm fabricated it

	const TMap<FString, const FQuestDataRow*> NoNodes;
	FQuestInPlacePlan Plan;
	PlanQuestInPlace(*Graph, Bundle, NoNodes, {}, Plan);

	for (const FQuestNodePlanEntry& E : Plan.Entries)
	{
		if (!E.bIsQuestlineSelf) continue;
		TestEqual(TEXT("A fabricated self row proposes no change"), E.Changes.Num(), 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_InstancedChildrenAreDiffed, "SimpleQuest.Resolver.Plan.InstancedChildren", TestFlags)
bool FQuestResolver_InstancedChildrenAreDiffed::RunTest(const FString& Parameters)
{
	// A reward is authored data living in its OWN row, not in a cell of its owner's. A plan that walks only a node's own
	// cells reports "nothing would change" while a re-import is about to rewrite every reward the questline grants — the
	// single most valuable thing an in-place preview could tell a designer, and the one it was silent about.
	UQuestlineNode_Reward* Owner = NewObject<UQuestlineNode_Reward>(GetTransientPackage());
	UXPReward* Reward = NewObject<UXPReward>(Owner);
	Owner->Rewards.Add(Reward);

	FProperty* AmountProp = UXPReward::StaticClass()->FindPropertyByName(TEXT("Amount"));
	TestNotNull(TEXT("Amount property resolved"), AmountProp);
	if (!AmountProp) { return false; }
	AmountProp->ImportText_Direct(TEXT("10"), AmountProp->ContainerPtrToValuePtr<void>(Reward), nullptr, PPF_None);

	FQuestDataBundle Bundle;
	FQuestDataTable Children;
	AddRow(Children, TEXT("n_reward/Rewards[0]"), { { TEXT("class"), TEXT("XPReward") }, { TEXT("Amount"), TEXT("99") } });
	Bundle.TablesByType.Add(TEXT("xpreward"), MoveTemp(Children));

	FQuestNodePlanEntry Entry;
	FQuestInPlacePlan Plan;
	DiffQuestInstancedChildren(Owner, TEXT("n_reward"), Bundle, Entry, Plan);

	TestEqual(TEXT("The reward's changed field is reported"), Entry.Changes.Num(), 1);
	if (Entry.Changes.Num() == 1)
	{
		// The path is what makes a nested change actionable — "Amount changed" on a node with four rewards says nothing.
		TestEqual(TEXT("...under its path"), Entry.Changes[0].Property, FString(TEXT("Rewards[0].Amount")));
		TestEqual(TEXT("...reading the incoming value"), Entry.Changes[0].IncomingText, FString(TEXT("99")));
		TestEqual(TEXT("...and the current one"), Entry.Changes[0].CurrentText, FString(TEXT("10")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_SilentSourceLeavesChildrenAlone, "SimpleQuest.Resolver.Plan.SilentChildren", TestFlags)
bool FQuestResolver_SilentSourceLeavesChildrenAlone::RunTest(const FString& Parameters)
{
	// The plan must agree with the restore path about silence, or it describes an apply that will not happen. The restore
	// path skips a property the bundle declares no children for; a plan reporting those rewards as removals would tell a
	// designer their data is about to vanish when nothing of the sort is pending.
	UQuestlineNode_Reward* Owner = NewObject<UQuestlineNode_Reward>(GetTransientPackage());
	Owner->Rewards.Add(NewObject<UXPReward>(Owner));

	FQuestDataBundle Bundle;   // says nothing about this owner at all

	FQuestNodePlanEntry Entry;
	FQuestInPlacePlan Plan;
	DiffQuestInstancedChildren(Owner, TEXT("n_reward"), Bundle, Entry, Plan);

	TestEqual(TEXT("A source that never mentions the property proposes no change"), Entry.Changes.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_EdgesCompareAcrossNamespaces, "SimpleQuest.Resolver.Plan.EdgeNamespaces", TestFlags)
bool FQuestResolver_EdgesCompareAcrossNamespaces::RunTest(const FString& Parameters)
{
	// Live wiring is always GUID-keyed; a studio's file names the same nodes by its own keys. Comparing the two raw would
	// report every unchanged edge as an addition AND a removal — a plan claiming a questline's entire wiring is being
	// rebuilt when nothing moved. Canonicalizing both sides first is the whole job.
	const FString GuidA = TEXT("4D88DDB0450CAE0BE0549F9F56892550");
	const FString GuidB = TEXT("643F4B0946C4741C952AACB8AC82550B");

	TMap<FString, FString> GuidByKey;
	GuidByKey.Add(TEXT("kill_boss"), GuidA);
	GuidByKey.Add(TEXT("guard_post"), GuidB);
	GuidByKey.Add(GuidA, GuidA);
	GuidByKey.Add(GuidB, GuidB);

	// No live nodes in this fixture, and the qualifiers here are already in resolved form - nothing to resolve against.
	// An empty map short-circuits the pin lookup, leaving this test measuring what it has always measured: that
	// ENDPOINT canonicalization works. The qualifier half is covered separately, against a real graph.
	const TMap<FString, const UQuestlineNodeBase*> NoNodes;

	TArray<FQuestDataEdge> Incoming = { { TEXT("kill_boss"), TEXT("activates(Any Outcome)"), TEXT("guard_post") } };
	TArray<FQuestDataEdge> Live     = { { GuidA,             TEXT("activates(Any Outcome)"), GuidB } };

	TArray<FQuestDataEdge> Added, Removed;
	CompareQuestEdges(Incoming, Live, GuidByKey, NoNodes, Added, Removed);
	TestEqual(TEXT("The same edge in two spellings is not an addition"), Added.Num(), 0);
	TestEqual(TEXT("...nor a removal"), Removed.Num(), 0);

	// Rewire the target: one edge goes, one arrives.
	Added.Reset(); Removed.Reset();
	TArray<FQuestDataEdge> Rewired = { { TEXT("kill_boss"), TEXT("activates(Any Outcome)"), TEXT("somewhere_else") } };
	CompareQuestEdges(Rewired, Live, GuidByKey, NoNodes, Added, Removed);
	TestEqual(TEXT("A rewire is one addition"), Added.Num(), 1);
	TestEqual(TEXT("...and one removal"), Removed.Num(), 1);

	// Containment is described elsewhere in the plan; counting it here would double-report.
	Added.Reset(); Removed.Reset();
	TArray<FQuestDataEdge> Contains = { { TEXT("kill_boss"), TEXT("contains(Rewards[0])"), TEXT("kill_boss/Rewards[0]") } };
	CompareQuestEdges(Contains, {}, GuidByKey, NoNodes, Added, Removed);
	TestEqual(TEXT("A contains edge is not wiring"), Added.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_PlanRefusesUndeliverableRows, "SimpleQuest.Resolver.Plan.RefusesUndeliverable", TestFlags)
bool FQuestResolver_PlanRefusesUndeliverableRows::RunTest(const FString& Parameters)
{
	// Resolving a deliberately-bogus class exhausts every lookup before refusing, and the engine narrates each miss. Declare
	// both so the run stays clean AND the exhaustion is asserted — a refusal that skipped the lookup would be a different bug.
	// The second match deliberately stops before the class name: engines differ on whether a failed lookup is narrated with a
	// package prefix ("Class None.X" vs "Class X"), and the name itself is already pinned by the line above.
	AddExpectedMessagePlain(TEXT("Short type name \"NoSuchNodeClass\" provided for TryFindType"), EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("Failed to find object 'Class"), EAutomationExpectedMessageFlags::Contains, 1);
	
	// A plan is a promise the apply step keeps. Promising to CREATE a node whose class does not resolve, or one whose level
	// nothing declares, is a promise the spawn path refuses — so the plan would report work that silently never happens, and
	// a designer reading it would believe their source landed. Refuse at planning time, where it is still free.
	UQuestlineGraph* Graph = NewObject<UQuestlineGraph>(GetTransientPackage());

	FQuestDataBundle Bundle;
	FQuestDataTable Content;
	AddRow(Content, TEXT("n_bogus"),  { { TEXT("graph"), TEXT("root") },        { TEXT("class"), TEXT("NoSuchNodeClass") } });
	AddRow(Content, TEXT("n_orphan"), { { TEXT("graph"), TEXT("no_such_box") }, { TEXT("class"), TEXT("QuestlineNode_Step") } });
	Bundle.TablesByType.Add(TEXT("content"), MoveTemp(Content));

	TMap<FString, const FQuestDataRow*> NodeRowsByKey;
	for (const FQuestDataRow& Row : Bundle.TablesByType[TEXT("content")].Rows) { NodeRowsByKey.Add(Row.Key, &Row); }

	FQuestInPlacePlan Plan;
	PlanQuestInPlace(*Graph, Bundle, NodeRowsByKey, {}, Plan);

	TestEqual(TEXT("Neither undeliverable row is promised as a create"), Plan.CountOf(EQuestNodePlanAction::Create), 0);
	TestEqual(TEXT("Both are refused instead"), Plan.Refusals.Num(), 2);
	TestFalse(TEXT("A plan carrying refusals is a no-op"), Plan.IsNoOp());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_ApplyWritesNestedChanges, "SimpleQuest.Resolver.Apply.NestedPath", TestFlags)
bool FQuestResolver_ApplyWritesNestedChanges::RunTest(const FString& Parameters)
{
	// Apply has to find the live property a change names, and a change names it by PATH. Those paths cannot be parsed: a
	// map-key segment carries an exported tag, dots and brackets included, so splitting on punctuation would mis-resolve.
	// Apply therefore re-walks the object with the same walk that produced the paths and matches the longest prefix — which
	// also means a path the plan can produce is always one apply can resolve, by construction.
	UQuestlineNode_Reward* Owner = NewObject<UQuestlineNode_Reward>(GetTransientPackage());
	UXPReward* Reward = NewObject<UXPReward>(Owner);
	Owner->Rewards.Add(Reward);

	FProperty* AmountProp = UXPReward::StaticClass()->FindPropertyByName(TEXT("Amount"));
	TestNotNull(TEXT("Amount property resolved"), AmountProp);
	if (!AmountProp) { return false; }
	void* AmountPtr = AmountProp->ContainerPtrToValuePtr<void>(Reward);
	AmountProp->ImportText_Direct(TEXT("10"), AmountPtr, nullptr, PPF_None);

	FQuestPropertyChange Change;
	Change.Property      = TEXT("Rewards[0].Amount");
	Change.IncomingValue = FQuestDataValue::MakeNumber(TEXT("99"));

	TArray<FString> Skipped;
	const int32 Written = ApplyQuestChangesToObject(Owner, TEXT("n_reward"), { Change }, Skipped);

	TestEqual(TEXT("The nested change was written"), Written, 1);
	TestEqual(TEXT("Nothing was skipped"), Skipped.Num(), 0);

	FString After;
	AmountProp->ExportTextItem_Direct(After, AmountPtr, nullptr, nullptr, PPF_None);
	TestEqual(TEXT("The live property now holds the incoming value"), After, FString(TEXT("99")));

	// A path naming nothing must be reported, never silently dropped — apply's failure mode is a designer believing a change
	// landed when it did not.
	Skipped.Reset();
	FQuestPropertyChange Bogus;
	Bogus.Property      = TEXT("Rewards[9].Nope");
	Bogus.IncomingValue = FQuestDataValue::MakeNumber(TEXT("1"));
	TestEqual(TEXT("An unresolvable path writes nothing"), ApplyQuestChangesToObject(Owner, TEXT("n_reward"), { Bogus }, Skipped), 0);
	TestEqual(TEXT("...and is reported"), Skipped.Num(), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_AbsentPolicySelectsTheSeed, "SimpleQuest.Resolver.Plan.AbsentPolicy", TestFlags)
bool FQuestResolver_AbsentPolicySelectsTheSeed::RunTest(const FString& Parameters)
{
	// A declared-but-blank cell is a statement about the default — but WHICH default, and whether blank is even allowed, is
	// the recipe's call. All three answers come out of one knob: what the comparison scratch is seeded with. Preserve seeds
	// from the live value so an absent cell changes nothing; Reset seeds from the class default so it resets; Require does
	// not seed at all, it refuses. Nothing else about the comparison differs between them.
	// (This exercises the PLANNER. Apply separately declines identity-bearing properties, which is a different guard.)
	auto MakeGraph = []()
	{
		UQuestlineGraph* G = NewObject<UQuestlineGraph>(GetTransientPackage());
		FProperty* P = UQuestlineGraph::StaticClass()->FindPropertyByName(TEXT("QuestlineID"));
		if (P) { P->ImportText_Direct(TEXT("Authored"), P->ContainerPtrToValuePtr<void>(G), nullptr, PPF_None); }
		return G;
	};
	auto MakeBundle = []()
	{
		FQuestDataBundle B;
		FQuestDataTable Self;
		FQuestDataRow Row;
		Row.Key = TEXT("whatever");
		Row.Cells.Add(TEXT("class"), FQuestDataValue::MakeString(TEXT("QuestlineGraph")));
		Row.Cells.Add(TEXT("QuestlineID"), FQuestDataValue::MakeEmpty());   // DECLARED, and left blank
		Self.Rows.Add(MoveTemp(Row));
		B.TablesByType.Add(TEXT("questline_graph"), MoveTemp(Self));
		return B;
	};
	auto SelfChanges = [](const FQuestInPlacePlan& Plan)
	{
		for (const FQuestNodePlanEntry& E : Plan.Entries) { if (E.bIsQuestlineSelf) return E.Changes.Num(); }
		return -1;
	};

	const TMap<FString, const FQuestDataRow*> NoNodes;

	{
		FQuestAbsentPolicyResolver Policies;   // Preserve is the default default
		FQuestInPlacePlan Plan;
		const FQuestDataBundle Bundle = MakeBundle();
		PlanQuestInPlace(*MakeGraph(), Bundle, NoNodes, {}, Plan, Policies);
		TestEqual(TEXT("Preserve: a blank cell proposes no change"), SelfChanges(Plan), 0);
		TestEqual(TEXT("Preserve: and refuses nothing"), Plan.Refusals.Num(), 0);
	}
	{
		FQuestAbsentPolicyResolver Policies;
		Policies.Default = EQuestAbsentFieldPolicy::Reset;
		FQuestInPlacePlan Plan;
		const FQuestDataBundle Bundle = MakeBundle();
		PlanQuestInPlace(*MakeGraph(), Bundle, NoNodes, {}, Plan, Policies);
		TestEqual(TEXT("Reset: a blank cell proposes the default"), SelfChanges(Plan), 1);
	}
	{
		FQuestAbsentPolicyResolver Policies;
		Policies.Default = EQuestAbsentFieldPolicy::Require;
		FQuestInPlacePlan Plan;
		const FQuestDataBundle Bundle = MakeBundle();
		PlanQuestInPlace(*MakeGraph(), Bundle, NoNodes, {}, Plan, Policies);
		TestEqual(TEXT("Require: a blank cell is refused"), Plan.Refusals.Num(), 1);
		TestEqual(TEXT("Require: and nothing is proposed"), SelfChanges(Plan), 0);
	}

	// A per-property override beats the default, which is the whole point of per-binding policy.
	{
		FQuestAbsentPolicyResolver Policies;
		Policies.Default = EQuestAbsentFieldPolicy::Reset;
		Policies.ByProperty.Add(TEXT("QuestlineID"), EQuestAbsentFieldPolicy::Preserve);
		FQuestInPlacePlan Plan;
		const FQuestDataBundle Bundle = MakeBundle();
		PlanQuestInPlace(*MakeGraph(), Bundle, NoNodes, {}, Plan, Policies);
		TestEqual(TEXT("A per-property override wins over the default"), SelfChanges(Plan), 0);
	}
	return true;
}

namespace
{
	// A real questline graph, in the transient package — the same four steps the asset factory performs. Cheap enough that
	// the mutating half of in-place can be unit-tested rather than only exercised by hand against a disposable asset, which
	// matters most for the operations that DESTROY.
	UQuestlineGraph* MakeTransientQuestlineGraph()
	{
		UQuestlineGraph* Graph = NewObject<UQuestlineGraph>(GetTransientPackage());
		Graph->QuestlineEdGraph = NewObject<UEdGraph>(Graph, NAME_None, RF_Transactional);
		Graph->QuestlineEdGraph->Schema = UQuestlineGraphSchema::StaticClass();
		Graph->QuestlineEdGraph->GetSchema()->CreateDefaultNodesForGraph(*Graph->QuestlineEdGraph);
		return Graph;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_ApplyRefusesUntrustworthyPlan, "SimpleQuest.Resolver.Apply.RefusesUntrustworthyPlan", TestFlags)
bool FQuestResolver_ApplyRefusesUntrustworthyPlan::RunTest(const FString& Parameters)
{
	// A refusal or a contested key says the planner could not describe the source — not that one row is unusual. Applying
	// the parts it DID describe would be acting on a description already known to be incomplete, so apply declines wholesale.
	UQuestlineGraph* Graph = MakeTransientQuestlineGraph();
	TestNotNull(TEXT("Transient questline graph built"), Graph->QuestlineEdGraph.Get());

	FQuestInPlacePlan Plan;
	Plan.Refusals.Add(TEXT("something the planner could not deliver"));

	FQuestDataBundle Bundle;
	const TMap<FString, const FQuestDataRow*> NoRows;
	FQuestApplyResult Result;
	ApplyQuestPlan(*Graph, Plan, Bundle, NoRows, Result, FQuestApplyOptions());

	TestTrue(TEXT("Apply refused the plan"), Result.bRefused);
	TestEqual(TEXT("...and wrote nothing"), Result.PropertiesWritten, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_ApplyCreatesDeclaredNodes, "SimpleQuest.Resolver.Apply.CreatesNodes", TestFlags)
bool FQuestResolver_ApplyCreatesDeclaredNodes::RunTest(const FString& Parameters)
{
	// The first ADDITIVE mutation. A source declaring a node the asset does not have plans as a create; applying it has to
	// actually put a node in the graph, at the level the row names, with its properties restored — and then the same source
	// planned again must have nothing left to create. That last part is the fixpoint, and it is what distinguishes "a node
	// was spawned" from "a node was spawned that the planner still does not recognise as the row's node".
	UQuestlineGraph* Graph = MakeTransientQuestlineGraph();
	const int32 NodesBefore = Graph->QuestlineEdGraph->Nodes.Num();

	FQuestDataBundle Bundle;
	FQuestDataTable Content;
	AddRow(Content, TEXT("n_new"), { { TEXT("graph"), TEXT("root") }, { TEXT("class"), TEXT("QuestlineNode_Step") } });
	Bundle.TablesByType.Add(TEXT("content"), MoveTemp(Content));

	TMap<FString, const FQuestDataRow*> NodeRowsByKey;
	for (const FQuestDataRow& Row : Bundle.TablesByType[TEXT("content")].Rows) { NodeRowsByKey.Add(Row.Key, &Row); }

	FQuestInPlacePlan Plan;
	PlanQuestInPlace(*Graph, Bundle, NodeRowsByKey, {}, Plan);
	TestEqual(TEXT("The new row plans as a create"), Plan.CountOf(EQuestNodePlanAction::Create), 1);

	FQuestApplyResult Result;
	ApplyQuestPlan(*Graph, Plan, Bundle, NodeRowsByKey, Result, FQuestApplyOptions());
	TestEqual(TEXT("One node was created"), Result.EntitiesCreated, 1);
	TestEqual(TEXT("...and it is actually in the graph"), Graph->QuestlineEdGraph->Nodes.Num(), NodesBefore + 1);

	FQuestInPlacePlan Replanned;
	PlanQuestInPlace(*Graph, Bundle, NodeRowsByKey, {}, Replanned);
	TestEqual(TEXT("Re-planning has nothing left to create"), Replanned.CountOf(EQuestNodePlanAction::Create), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_ApplyWiresDeclaredEdges, "SimpleQuest.Resolver.Apply.WiresEdges", TestFlags)
bool FQuestResolver_ApplyWiresDeclaredEdges::RunTest(const FString& Parameters)
{
	// Wiring is the relationship half of a questline, and until now apply could build every node a source declared and leave
	// them all disconnected. The fixpoint is the real assertion: after applying, the same source must report no wiring delta,
	// which means the link that was made is the link the comparison recognises — not merely that MakeLinkTo was called.
	UQuestlineGraph* Graph = MakeTransientQuestlineGraph();
	const UQuestlineNodeBase* Entry = nullptr;
	for (UEdGraphNode* N : Graph->QuestlineEdGraph->Nodes) { if ((Entry = Cast<UQuestlineNodeBase>(N)) != nullptr) break; }
	TestNotNull(TEXT("The schema's default entry node is present"), Entry);
	if (!Entry) { return false; }

	const FString EntryKey = Entry->QuestGuid.ToString(EGuidFormats::Digits);

	FQuestDataBundle Bundle;
	FQuestDataTable Content;
	AddRow(Content, *EntryKey,   { { TEXT("graph"), TEXT("root") }, { TEXT("class"), *Entry->GetClass()->GetName() } });
	AddRow(Content, TEXT("n_step"), { { TEXT("graph"), TEXT("root") }, { TEXT("class"), TEXT("QuestlineNode_Step") } });
	Bundle.TablesByType.Add(TEXT("content"), MoveTemp(Content));
	Bundle.Edges.Add({ EntryKey, TEXT("activates(Entered)"), TEXT("n_step") });

	TMap<FString, const FQuestDataRow*> NodeRowsByKey;
	for (const FQuestDataRow& Row : Bundle.TablesByType[TEXT("content")].Rows) { NodeRowsByKey.Add(Row.Key, &Row); }

	FQuestInPlacePlan Plan;
	PlanQuestInPlace(*Graph, Bundle, NodeRowsByKey, {}, Plan);
	TestEqual(TEXT("The step plans as a create"), Plan.CountOf(EQuestNodePlanAction::Create), 1);
	TestEqual(TEXT("The edge plans as an addition"), Plan.AddedEdges.Num(), 1);

	FQuestApplyResult Result;
	ApplyQuestPlan(*Graph, Plan, Bundle, NodeRowsByKey, Result, FQuestApplyOptions());
	TestEqual(TEXT("The node was created"), Result.EntitiesCreated, 1);
	TestEqual(TEXT("The edge was wired"), Result.EdgesChanged, 1);

	FQuestInPlacePlan Replanned;
	PlanQuestInPlace(*Graph, Bundle, NodeRowsByKey, {}, Replanned);
	TestEqual(TEXT("Re-planning has nothing left to create"), Replanned.CountOf(EQuestNodePlanAction::Create), 0);
	TestEqual(TEXT("Re-planning has no wiring delta"), Replanned.AddedEdges.Num(), 0);
	TestEqual(TEXT("...in either direction"), Replanned.RemovedEdges.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_ApplyDeletesOrphansOnlyWhenAsked, "SimpleQuest.Resolver.Apply.DeletesOrphans", TestFlags)
bool FQuestResolver_ApplyDeletesOrphansOnlyWhenAsked::RunTest(const FString& Parameters)
{
	// The only operation in this arc that DESTROYS, so it is opt-in twice over: the plan reports an orphan regardless, and
	// apply removes one only when explicitly permitted. The schema's default entry node is a genuine orphan here — it exists,
	// no source mentions it, and it sits in a level the source DOES declare, which is exactly the case the scoping rule
	// admits. A node outside the declared levels would not be an orphan at all.
	UQuestlineGraph* Graph = MakeTransientQuestlineGraph();
	const int32 NodesBefore = Graph->QuestlineEdGraph->Nodes.Num();
	TestEqual(TEXT("The harness starts with the schema's default node"), NodesBefore, 1);

	FQuestDataBundle Bundle;
	FQuestDataTable Content;
	AddRow(Content, TEXT("n_step"), { { TEXT("graph"), TEXT("root") }, { TEXT("class"), TEXT("QuestlineNode_Step") } });
	Bundle.TablesByType.Add(TEXT("content"), MoveTemp(Content));

	TMap<FString, const FQuestDataRow*> NodeRowsByKey;
	for (const FQuestDataRow& Row : Bundle.TablesByType[TEXT("content")].Rows) { NodeRowsByKey.Add(Row.Key, &Row); }

	FQuestInPlacePlan Plan;
	PlanQuestInPlace(*Graph, Bundle, NodeRowsByKey, {}, Plan);
	TestEqual(TEXT("The unmentioned node plans as an orphan"), Plan.CountOf(EQuestNodePlanAction::Orphan), 1);

	// Not permitted: the orphan is reported and left exactly where it is.
	{
		FQuestApplyResult Result;
		FQuestApplyOptions Options;   // bDeleteOrphanedNodes stays false
		ApplyQuestPlan(*Graph, Plan, Bundle, NodeRowsByKey, Result, Options);
		TestEqual(TEXT("Nothing is deleted without permission"), Result.EntitiesDeleted, 0);
		TestTrue(TEXT("The orphan is still in the graph"), Graph->QuestlineEdGraph->Nodes.Num() >= NodesBefore);
	}

	// Permitted: it goes, and re-planning no longer sees an orphan.
	{
		FQuestInPlacePlan Fresh;
		PlanQuestInPlace(*Graph, Bundle, NodeRowsByKey, {}, Fresh);
		FQuestApplyResult Result;
		FQuestApplyOptions Options;
		Options.bDeleteOrphanedNodes = true;
		ApplyQuestPlan(*Graph, Fresh, Bundle, NodeRowsByKey, Result, Options);
		TestEqual(TEXT("The orphan is deleted when asked"), Result.EntitiesDeleted, 1);
		FQuestInPlacePlan Replanned;
		PlanQuestInPlace(*Graph, Bundle, NodeRowsByKey, {}, Replanned);
		TestEqual(TEXT("Re-planning reports no orphan"), Replanned.CountOf(EQuestNodePlanAction::Orphan), 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_ApplyIsOneUndoStep, "SimpleQuest.Resolver.Apply.UndoRevertsWholeApply", TestFlags)
bool FQuestResolver_ApplyIsOneUndoStep::RunTest(const FString& Parameters)
{
	/**
	 * "One undo reverses an entire apply" is a promise the resolver makes and, until this test, nothing checked. Every other
	 * apply test runs with no transaction open, so GUndo is null and every Modify() inside ApplyQuestPlan is a no-op - the whole
	 * lot could be deleted and the suite would stay green.
	 * TWO conditions gate SaveToTransactionBuffer, not one: an open transaction AND RF_Transactional on the object. A test
	 * that opens a transaction over objects lacking the flag proves nothing, so this leans on MakeTransientQuestlineGraph
	 * setting it on the inner UEdGraph and on SpawnQuestNodeFromRow setting it on every node it creates.
	 */
	if (!GEditor)
	{
		AddError(TEXT("No GEditor - this test needs the editor transaction buffer"));
		return false;
	}

	UQuestlineGraph* Graph = MakeTransientQuestlineGraph();
	const int32 NodesBefore = Graph->QuestlineEdGraph->Nodes.Num();

	FQuestDataBundle Bundle;
	FQuestDataTable Content;
	AddRow(Content, TEXT("n_undo"), { { TEXT("graph"), TEXT("root") }, { TEXT("class"), TEXT("QuestlineNode_Step") } });
	Bundle.TablesByType.Add(TEXT("content"), MoveTemp(Content));

	TMap<FString, const FQuestDataRow*> NodeRowsByKey;
	for (const FQuestDataRow& Row : Bundle.TablesByType[TEXT("content")].Rows) { NodeRowsByKey.Add(Row.Key, &Row); }

	FQuestInPlacePlan Plan;
	PlanQuestInPlace(*Graph, Bundle, NodeRowsByKey, {}, Plan);
	TestEqual(TEXT("The row plans as a create"), Plan.CountOf(EQuestNodePlanAction::Create), 1);

	// ApplyQuestPlan deliberately does not own the transaction - its caller does - so the test has to BE the caller.
	GEditor->BeginTransaction(NSLOCTEXT("QuestResolverTests", "ApplyUndoTest", "Apply Quest Import"));
	FQuestApplyResult Result;
	ApplyQuestPlan(*Graph, Plan, Bundle, NodeRowsByKey, Result, FQuestApplyOptions());
	GEditor->EndTransaction();

	TestEqual(TEXT("One node was created"), Result.EntitiesCreated, 1);
	TestEqual(TEXT("...and it is in the graph"), Graph->QuestlineEdGraph->Nodes.Num(), NodesBefore + 1);

	// The assertion that earns the test. UEdGraph::AddNode does NOT Modify() - it appends and notifies - so the Level->Modify()
	// inside the create pass is the only thing recording the node array. Remove it and this line is what goes red.
	GEditor->UndoTransaction();
	TestEqual(TEXT("Undo reversed the create"), Graph->QuestlineEdGraph->Nodes.Num(), NodesBefore);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_PasteClearsImportProvenance, "SimpleQuest.Resolver.Identity.PasteClearsProvenance", TestFlags)
bool FQuestResolver_PasteClearsImportProvenance::RunTest(const FString& Parameters)
{
	// Pasting a node inside a graph is the ENTIRE duplicate-identity failure mode. The GUID is already regenerated, but the
	// studio key the node was imported under is not — so the copy still claims to be the source row's node, and one row
	// resolves to two nodes. The planner refuses that collision rather than picking a winner by hash order, which is correct
	// but leaves a designer holding a plan they cannot act on until they fix it by hand. Better not to create it.
	UQuestlineNode_Step* Node = NewObject<UQuestlineNode_Step>(GetTransientPackage());
	Node->ImportSourceKey = TEXT("kill_boss");
	const FGuid BeforeGuid = Node->QuestGuid;

	Node->PostPasteNode();

	TestTrue(TEXT("Paste mints a fresh identity"), Node->QuestGuid != BeforeGuid);
	TestTrue(TEXT("Paste clears the import provenance"), Node->ImportSourceKey.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_UndoRestoresAMovedNode, "SimpleQuest.Resolver.Apply.UndoRestoresMovedNode", TestFlags)
bool FQuestResolver_UndoRestoresAMovedNode::RunTest(const FString& Parameters)
{
	/**
	 * A move is a REPARENT, so undoing one has to put the node back in the graph it came FROM - not merely take it out of
	 * the one it went to. Those two outcomes are indistinguishable to a test that only counts the destination, and the
	 * failure between them is real: a half-reverted move leaves the node parented to the container but absent from both
	 * node arrays, belonging to no graph at all. Asserting membership on BOTH sides is the only way to tell them apart,
	 * and it is the assertion UndoRevertsWholeApply structurally cannot make, because a create has no source graph.
	 */
	if (!GEditor)
	{
		AddError(TEXT("No GEditor - this test needs the editor transaction buffer"));
		return false;
	}

	UQuestlineGraph* Graph = MakeTransientQuestlineGraph();
	UEdGraph* Root = Graph->QuestlineEdGraph;

	// Built directly rather than through an import, so the move is the ONLY thing under test - a create landing in the
	// same run would make a failure ambiguous between the two passes.
	UQuestlineNode_Quest* Container = NewObject<UQuestlineNode_Quest>(Root, NAME_None, RF_Transactional);
	Container->QuestGuid = FGuid::NewGuid();
	Root->AddNode(Container);
	Container->PostPlacedNewNode();   // this is what builds the inner graph

	UQuestlineNode_Step* Step = NewObject<UQuestlineNode_Step>(Root, NAME_None, RF_Transactional);
	Step->QuestGuid = FGuid::NewGuid();
	Root->AddNode(Step);
	Step->PostPlacedNewNode();

	UEdGraph* Inner = Container->GetInnerGraph();
	TestNotNull(TEXT("The container built an inner graph"), Inner);
	if (!Inner) { return false; }

	const FString ContainerKey = Container->QuestGuid.ToString(EGuidFormats::Digits);
	const FString StepKey      = Step->QuestGuid.ToString(EGuidFormats::Digits);

	FQuestDataBundle Bundle;
	FQuestDataTable Content;
	AddRow(Content, *ContainerKey, { { TEXT("graph"), TEXT("root") },  { TEXT("class"), TEXT("QuestlineNode_Quest") } });
	AddRow(Content, *StepKey,      { { TEXT("graph"), *ContainerKey }, { TEXT("class"), TEXT("QuestlineNode_Step") } });
	Bundle.TablesByType.Add(TEXT("content"), MoveTemp(Content));

	TMap<FString, const FQuestDataRow*> NodeRowsByKey;
	for (const FQuestDataRow& Row : Bundle.TablesByType[TEXT("content")].Rows) { NodeRowsByKey.Add(Row.Key, &Row); }

	FQuestInPlacePlan Plan;
	PlanQuestInPlace(*Graph, Bundle, NodeRowsByKey, {}, Plan);
	TestEqual(TEXT("Nothing is refused - the source declares no wiring to cross a boundary"), Plan.Refusals.Num(), 0);

	const FQuestNodePlanEntry* Entry = Plan.Entries.FindByPredicate(
		[&StepKey](const FQuestNodePlanEntry& E){ return E.Key == StepKey; });
	TestNotNull(TEXT("The Step is planned"), Entry);
	if (!Entry) { return false; }
	TestTrue(TEXT("...as a move"), Entry->bMoved);

	GEditor->BeginTransaction(NSLOCTEXT("QuestResolverTests", "MoveUndoTest", "Apply Quest Import"));
	FQuestApplyResult Result;
	ApplyQuestPlan(*Graph, Plan, Bundle, NodeRowsByKey, Result, FQuestApplyOptions());
	GEditor->EndTransaction();

	TestEqual(TEXT("One node moved"), Result.NodesMoved, 1);
	TestTrue(TEXT("The Step is in the container"), Inner->Nodes.Contains(Step));
	TestFalse(TEXT("The moved Step is still in the graph it left"), Root->Nodes.Contains(Step));

	GEditor->UndoTransaction();

	// BOTH sides, deliberately. "Gone from the container" is equally true of a node that ended up nowhere.
	TestTrue(TEXT("Undo returned the Step to the graph it came from"), Root->Nodes.Contains(Step));
	TestFalse(TEXT("After undo, the Step is still in the container"), Inner->Nodes.Contains(Step));
	return true;
}

// THE ENDPOINT -> BUNDLE SEAM, EXERCISED FOR REAL. Every other test in this file hand-builds its FQuestDataBundle, so the
// suite pins bundle -> plan -> apply and takes the READER on faith. A divergence there — a different key spelling, a cell
// degraded to a string, a missing self row — passes all 37 while the system is wrong. This is the only test that can
// contradict the shape the others assume, and it is the arm reverse-apply will be built on top of.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_DataTableReadProducesTypedBundle,
	"SimpleQuest.Resolver.DataTableReadProducesTypedBundle", TestFlags)
bool FQuestResolver_DataTableReadProducesTypedBundle::RunTest(const FString& Parameters)
{
	UDataTable* Table = NewObject<UDataTable>(GetTransientPackage(), TEXT("DT_ResolverReadProbe"));
	Table->RowStruct = FQuestResolverTestRow::StaticStruct();
	Table->AddToRoot();   // the soft pointer below resolves through the live object; don't let GC race the assertions

	FQuestResolverTestRow Boss;
	Boss.type   = TEXT("step");
	Boss.label  = TEXT("Kill the boss");
	Boss.amount = 5;
	Table->AddRow(TEXT("kill_boss"), Boss);

	// Left at struct defaults deliberately. A DataTable row HAS a value for every field — absence is not expressible —
	// so these must arrive as cells that are PRESENT with Kind::Empty, never as missing cells.
	FQuestResolverTestRow Talk;
	Talk.type  = TEXT("step");
	Talk.label = TEXT("Talk to the smith");
	Table->AddRow(TEXT("talk_smith"), Talk);

	FQuestDataEndpoint Endpoint;
	Endpoint.Kind  = EQuestEndpointKind::DataTable;
	Endpoint.Table = TSoftObjectPtr<UDataTable>(Table);

	FQuestDataBundle Bundle;
	FString Error;
	const bool bRead = ReadEndpointBundle(Endpoint, Bundle, Error);
	if (!TestTrue(TEXT("A loadable table with rows reads"), bRead))
	{
		AddError(FString::Printf(TEXT("ReadEndpointBundle failed: %s"), *Error));
		Table->RemoveFromRoot();
		return false;
	}

	const FQuestDataTable* Content = Bundle.TablesByType.Find(TEXT("content"));
	const FQuestDataTable* Self    = Bundle.TablesByType.Find(TEXT("questline_graph"));
	TestNotNull(TEXT("The flat content table is stemmed 'content'"), Content);
	TestNotNull(TEXT("A self-row table is synthesized"), Self);
	TestTrue(TEXT("bSelfRowSynthesized marks that identity as ours, not the author's"), Bundle.bSelfRowSynthesized);
	if (!Content || !Self) { Table->RemoveFromRoot(); return false; }

	// Columns are the row struct's AUTHORED field names — the spelling reverse-apply must write back.
	TestEqual(TEXT("One column per row-struct field"), Content->Columns.Num(), 4);
	TestTrue(TEXT("Columns carry authored names"),
		Content->Columns.Contains(TEXT("type"))   && Content->Columns.Contains(TEXT("label")) &&
		Content->Columns.Contains(TEXT("amount")) && Content->Columns.Contains(TEXT("outcome")));

	// Row.Key is the row NAME. This is the convention a CLAIM is expressed in, so reverse-apply addresses rows the same way.
	const FQuestDataRow* BossRow = Content->Rows.FindByPredicate([](const FQuestDataRow& R){ return R.Key == TEXT("kill_boss"); });
	const FQuestDataRow* TalkRow = Content->Rows.FindByPredicate([](const FQuestDataRow& R){ return R.Key == TEXT("talk_smith"); });
	TestNotNull(TEXT("Row.Key is the row NAME"), BossRow);
	TestNotNull(TEXT("Every row is read"), TalkRow);

	if (BossRow)
	{
		const FQuestDataValue* Label  = BossRow->Cells.Find(TEXT("label"));
		const FQuestDataValue* Amount = BossRow->Cells.Find(TEXT("amount"));
		if (TestNotNull(TEXT("A string column produces a cell"), Label))
		{
			TestEqual(TEXT("A string field is Kind::String"), (int32)Label->Kind, (int32)EQuestDataValueKind::String);
			TestEqual(TEXT("...carrying its value"), Label->StringForm, FString(TEXT("Kill the boss")));
		}
		// TYPED, not degraded. This arm has the FProperty in hand, so a number must NOT arrive as a String the way a
		// text provider would deliver it — that difference is the whole reason the DataTable arm is not a format provider.
		if (TestNotNull(TEXT("A numeric column produces a cell"), Amount))
		{
			TestEqual(TEXT("A numeric field is Kind::Number, not String"), (int32)Amount->Kind, (int32)EQuestDataValueKind::Number);
			TestEqual(TEXT("...carrying its value"), Amount->StringForm, FString(TEXT("5")));
		}
	}

	if (TalkRow)
	{
		const FQuestDataValue* Amount  = TalkRow->Cells.Find(TEXT("amount"));
		const FQuestDataValue* Outcome = TalkRow->Cells.Find(TEXT("outcome"));
		if (TestNotNull(TEXT("An at-default numeric field is still PRESENT as a cell"), Amount))
		{
			TestEqual(TEXT("...with Kind::Empty"), (int32)Amount->Kind, (int32)EQuestDataValueKind::Empty);
		}
		if (TestNotNull(TEXT("An unset tag field is present too"), Outcome))
		{
			TestEqual(TEXT("...and Empty"), (int32)Outcome->Kind, (int32)EQuestDataValueKind::Empty);
		}
	}

	// The synthesized identity is the sanitized ASSET NAME — the analogue of the folder name a file source is read from.
	if (Self->Rows.Num() == 1)
	{
		const FString Expected = FSimpleQuestEditorUtilities::SanitizeQuestlineTagSegment(Table->GetName());
		TestEqual(TEXT("Self-row key is the sanitized asset name"), Self->Rows[0].Key, Expected);
		TestEqual(TEXT("Self row declares the graph class"), Self->Rows[0].Get(TEXT("class")), FString(TEXT("QuestlineGraph")));
		TestEqual(TEXT("Self row carries QuestlineID"), Self->Rows[0].Get(TEXT("QuestlineID")), Expected);
	}
	else
	{
		AddError(FString::Printf(TEXT("Expected exactly one synthesized self row, got %d"), Self->Rows.Num()));
	}

	// THE PAIRED KNOWN-BAD, matching this file's stated discipline: green is only trustworthy once the reader has gone red.
	// An empty table must REFUSE rather than yield an empty bundle, which a planner would read as "delete everything".
	UDataTable* EmptyTable = NewObject<UDataTable>(GetTransientPackage(), TEXT("DT_ResolverReadProbeEmpty"));
	EmptyTable->RowStruct = FQuestResolverTestRow::StaticStruct();
	EmptyTable->AddToRoot();

	FQuestDataEndpoint EmptyEndpoint;
	EmptyEndpoint.Kind  = EQuestEndpointKind::DataTable;
	EmptyEndpoint.Table = TSoftObjectPtr<UDataTable>(EmptyTable);

	FQuestDataBundle EmptyBundle;
	FString EmptyError;
	TestFalse(TEXT("Reading a table with no rows succeeds"), ReadEndpointBundle(EmptyEndpoint, EmptyBundle, EmptyError));
	TestTrue(TEXT("...with a stated reason"), !EmptyError.IsEmpty());

	EmptyTable->RemoveFromRoot();
	Table->RemoveFromRoot();
	return true;
}

// THE OUTBOUND PLANNER'S DISPOSITIONS. Territory here is not a policy the test configures - it is the incoming key set,
// because reverse mapping keys every row by the node's claim. So this also pins the claim model itself: a row nothing
// claims must be COUNTED and never entered, which is what stops a graph describing two rows from proposing anything
// about the rest of a studio's table.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_RowPlanClaimsOnlyWhatItKeys,
	"SimpleQuest.Resolver.RowPlanClaimsOnlyWhatItKeys", TestFlags)
bool FQuestResolver_RowPlanClaimsOnlyWhatItKeys::RunTest(const FString& Parameters)
{
	UDataTable* Table = NewObject<UDataTable>(GetTransientPackage(), TEXT("DT_RowPlanProbe"));
	Table->RowStruct = FQuestResolverTestRow::StaticStruct();
	Table->AddToRoot();

	FQuestResolverTestRow Boss;
	Boss.type  = TEXT("step");
	Boss.label = TEXT("Slay the boss");
	Table->AddRow(TEXT("kill_boss"), Boss);

	FQuestResolverTestRow Patrol;
	Patrol.type  = TEXT("step");
	Patrol.label = TEXT("Walk the wall");
	Table->AddRow(TEXT("patrol"), Patrol);

	// Belongs to the studio. No node claims it, so the plan must not mention it beyond the count.
	FQuestResolverTestRow Theirs;
	Theirs.type  = TEXT("step");
	Theirs.label = TEXT("Not ours");
	Table->AddRow(TEXT("studio_only"), Theirs);

	FQuestDataBundle Bundle;
	FQuestDataTable Content;
	AddRow(Content, TEXT("kill_boss"),  { { TEXT("type"), TEXT("step") }, { TEXT("label"), TEXT("Kill the boss") } });
	AddRow(Content, TEXT("patrol"),     { { TEXT("type"), TEXT("step") }, { TEXT("label"), TEXT("Walk the wall") } });
	AddRow(Content, TEXT("talk_smith"), { { TEXT("type"), TEXT("step") }, { TEXT("label"), TEXT("Talk to the smith") } });
	Bundle.TablesByType.Add(TEXT("content"), MoveTemp(Content));

	UQuestImportMapping* Mapping = MakeMapping();   // discriminator "type"; no bindings, so nothing can be unwritable

	FQuestInPlacePlan Plan;
	PlanQuestRowsIntoTable(Bundle, *Table, *Mapping, Plan);

	TestEqual(TEXT("The plan states which way it points"), (int32)Plan.Direction, (int32)EQuestPlanDirection::IntoTable);
	TestTrue(TEXT("Nothing is refused"), Plan.Refusals.IsEmpty());
	TestEqual(TEXT("One entry per claimed row, and only those"), Plan.Entries.Num(), 3);

	// A row in the table that no node claims: counted, never entered. This is the whole territory rule in one assertion.
	TestEqual(TEXT("An unclaimed row is counted"), Plan.UnclaimedRowCount, 1);
	TestFalse(TEXT("The unclaimed row has a plan entry"),
		Plan.Entries.ContainsByPredicate([](const FQuestNodePlanEntry& E){ return E.Key == TEXT("studio_only"); }));

	const FQuestNodePlanEntry* Boss2   = Plan.Entries.FindByPredicate([](const FQuestNodePlanEntry& E){ return E.Key == TEXT("kill_boss"); });
	const FQuestNodePlanEntry* Patrol2 = Plan.Entries.FindByPredicate([](const FQuestNodePlanEntry& E){ return E.Key == TEXT("patrol"); });
	const FQuestNodePlanEntry* Smith   = Plan.Entries.FindByPredicate([](const FQuestNodePlanEntry& E){ return E.Key == TEXT("talk_smith"); });

	if (TestNotNull(TEXT("A claimed row the table already has is an Update"), Boss2))
	{
		TestEqual(TEXT("...Update"), (int32)Boss2->Action, (int32)EQuestNodePlanAction::Update);
		TestEqual(TEXT("...with exactly the differing cell"), Boss2->Changes.Num(), 1);
		if (Boss2->Changes.Num() == 1)
		{
			TestEqual(TEXT("...naming the column"), Boss2->Changes[0].Property, FString(TEXT("label")));
			TestEqual(TEXT("...showing what the table holds"), Boss2->Changes[0].CurrentText, FString(TEXT("Slay the boss")));
		}
	}
	// A cell the graph and the table agree on is not a change. Without this, every apply would rewrite every row and
	// "already matches" could never be said honestly.
	if (TestNotNull(TEXT("A row that already agrees still plans"), Patrol2))
	{
		TestEqual(TEXT("...as an Update"), (int32)Patrol2->Action, (int32)EQuestNodePlanAction::Update);
		TestEqual(TEXT("...carrying no changes"), Patrol2->Changes.Num(), 0);
	}
	if (TestNotNull(TEXT("A claimed row the table lacks is a Create"), Smith))
	{
		TestEqual(TEXT("...Create"), (int32)Smith->Action, (int32)EQuestNodePlanAction::Create);
	}

	// Columns the bundle never mentions are untouched: amount and outcome are absent from every row above, and the
	// declare-versus-silence contract says a source that omits a property is not asserting anything about it.
	TestTrue(TEXT("An omitted column produces no change anywhere"),
		!Plan.Entries.ContainsByPredicate([](const FQuestNodePlanEntry& E)
		{
			return E.Changes.ContainsByPredicate([](const FQuestPropertyChange& C)
			{
				return C.Property == TEXT("amount") || C.Property == TEXT("outcome");
			});
		}));

	Table->RemoveFromRoot();
	return true;
}

// THE REFUSALS, because a planner that has stopped refusing looks exactly like one with nothing to refuse. Each case
// here is a way an outbound write could quietly lose data in an asset we do not own.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_RowPlanRefusesUnwritableAndAmbiguous,
	"SimpleQuest.Resolver.RowPlanRefusesUnwritableAndAmbiguous", TestFlags)
bool FQuestResolver_RowPlanRefusesUnwritableAndAmbiguous::RunTest(const FString& Parameters)
{
	UDataTable* Table = NewObject<UDataTable>(GetTransientPackage(), TEXT("DT_RowPlanRefuseProbe"));
	Table->RowStruct = FQuestResolverTestRow::StaticStruct();
	Table->AddToRoot();

	FQuestResolverTestRow Boss;
	Boss.type = TEXT("step");
	Table->AddRow(TEXT("kill_boss"), Boss);

	// A column the RECIPE binds that the destination has no field for. Inbound this is a warning - the graph ignores it.
	// Outbound it is data loss into someone else's table, so it must refuse.
	UQuestImportMapping* Mapping = MakeMapping();
	AddBinding(*Mapping, TEXT("reward_gold"), TEXT("Amount"));

	FQuestDataBundle Bundle;
	FQuestDataTable Content;
	AddRow(Content, TEXT("kill_boss"), { { TEXT("type"), TEXT("step") }, { TEXT("reward_gold"), TEXT("50") } });
	// Two rows answering to one key: neither is planned, and neither claimant is picked by iteration order.
	AddRow(Content, TEXT("twin"), { { TEXT("type"), TEXT("step") } });
	AddRow(Content, TEXT("twin"), { { TEXT("type"), TEXT("step") } });
	Bundle.TablesByType.Add(TEXT("content"), MoveTemp(Content));

	FQuestInPlacePlan Plan;
	PlanQuestRowsIntoTable(Bundle, *Table, *Mapping, Plan);

	TestTrue(TEXT("A bound column with no destination field is refused"),
		Plan.Refusals.ContainsByPredicate([](const FString& R){ return R.Contains(TEXT("reward_gold")); }));
	TestTrue(TEXT("A duplicated key is reported ambiguous"), Plan.AmbiguousKeys.Contains(TEXT("twin")));
	TestFalse(TEXT("A claimant of the duplicated key is planned"),
		Plan.Entries.ContainsByPredicate([](const FQuestNodePlanEntry& E){ return E.Key == TEXT("twin"); }));

	// A table with no row struct has no layout to write into at all - refused before any row is examined.
	UDataTable* NoStruct = NewObject<UDataTable>(GetTransientPackage(), TEXT("DT_RowPlanNoStruct"));
	NoStruct->AddToRoot();
	FQuestInPlacePlan StructlessPlan;
	PlanQuestRowsIntoTable(Bundle, *NoStruct, *Mapping, StructlessPlan);
	TestFalse(TEXT("A table with no row struct plans with no refusals"), StructlessPlan.Refusals.IsEmpty());
	TestEqual(TEXT("...before planning anything"), StructlessPlan.Entries.Num(), 0);

	// And the bundle-shape guard: no flat content table means reverse mapping never ran.
	FQuestDataBundle Unmapped;
	FQuestInPlacePlan UnmappedPlan;
	PlanQuestRowsIntoTable(Unmapped, *Table, *Mapping, UnmappedPlan);
	TestFalse(TEXT("A bundle with no content table plans with no refusals"), UnmappedPlan.Refusals.IsEmpty());

	NoStruct->RemoveFromRoot();
	Table->RemoveFromRoot();
	return true;
}

// THE DISPATCH - which 67 green tests say nothing about, because nothing reached it. "Destination ownership picks the
// verb" is the rule this entire direction rests on, and an operation that quietly took the FOLDER path with a table
// endpoint would be indistinguishable from one that worked, right up until it wrote a marker into someone's content dir.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_ExportPlansRatherThanWritesIntoATable,
	"SimpleQuest.Resolver.ExportPlansRatherThanWritesIntoATable", TestFlags)
bool FQuestResolver_ExportPlansRatherThanWritesIntoATable::RunTest(const FString& Parameters)
{
	UQuestlineGraph* Graph = MakeTransientQuestlineGraph();

	UDataTable* Table = NewObject<UDataTable>(GetTransientPackage(), TEXT("DT_ExportDispatchProbe"));
	Table->RowStruct = FQuestResolverTestRow::StaticStruct();
	Table->AddToRoot();

	FQuestResolverTestRow Theirs;
	Theirs.type  = TEXT("step");
	Theirs.label = TEXT("Not ours");
	Table->AddRow(TEXT("studio_only"), Theirs);

	FQuestExportRequest Request;
	Request.Graph          = Graph;
	Request.Endpoint.Kind  = EQuestEndpointKind::DataTable;
	Request.Endpoint.Table = TSoftObjectPtr<UDataTable>(Table);

	// WITHOUT a recipe. A canonical export writes OUR vocabulary, which is not a destination column set - refused up
	// front rather than discovered one unmatched column at a time.
	{
		FQuestExportOutcome Out;
		TestFalse(TEXT("A table destination with no Mapping succeeds"), QuestExport_Run(Request, Out));
		TestFalse(TEXT("The refused run reports that it exported"), Out.bExported);
		TestFalse(TEXT("The refused run reports that it planned"), Out.bPlanned);
		TestTrue(TEXT("...with a reason naming the Mapping"), Out.Error.Contains(TEXT("Mapping")));
	}

	// WITH one. The same call now PLANS, and must not fall through to folders, ownership markers and staged replacement.
	{
		Request.Mapping = MakeMapping();

		FQuestExportOutcome Out;
		TestTrue(TEXT("A table destination with a Mapping succeeds"), QuestExport_Run(Request, Out));
		TestTrue(TEXT("...error-free"), Out.Error.IsEmpty());
		TestTrue(TEXT("...having PLANNED"), Out.bPlanned);
		TestFalse(TEXT("The table run reports that it exported"), Out.bExported);
		TestEqual(TEXT("The plan states its direction"), (int32)Out.RowPlan.Direction, (int32)EQuestPlanDirection::IntoTable);

		// Filed under the QUESTLINE. The broker holds one record per questline and the panel finds by the asset it is
		// open on, so a plan keyed to the table is a plan nothing ever looks for.
		TestEqual(TEXT("The plan is filed under the questline"), Out.RowPlan.TargetAssetPath, Graph->GetPathName());

		// And still says which table it would write into. The two paths are easy to conflate precisely because one of them
		// is absent by default, so assert them as a PAIR - a destination silently equal to the questline passes neither.
		TestEqual(TEXT("...while naming the table it writes into"), Out.RowPlan.DestinationAssetPath, Table->GetPathName());

		// The studio's row is theirs. Counted, never entered - the territory rule, reached through the real operation
		// rather than by calling the planner directly.
		TestTrue(TEXT("An unclaimed row is counted"), Out.RowPlan.UnclaimedRowCount >= 1);
		TestFalse(TEXT("The unclaimed row has a plan entry"), Out.RowPlan.Entries.ContainsByPredicate(
			[](const FQuestNodePlanEntry& E){ return E.Key == TEXT("studio_only"); }));

		// Proof the folder arm never ran: OutDir is assigned below the dispatch, so it can only be set if we fell through.
		TestTrue(TEXT("No export folder was resolved"), Out.OutDir.IsEmpty());
		TestEqual(TEXT("No files were written"), Out.FilesWritten, 0);
	}

	Table->RemoveFromRoot();
	return true;
}

// APPLY WRITES WHAT THE PLAN NAMES AND NOTHING ELSE. The declare-versus-silence contract reaching into an asset we do
// not own: a field the source never mentioned must survive untouched, and a created row must hold the STRUCT's defaults
// rather than whatever the allocation contained.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_RowApplyWritesOnlyWhatThePlanNames,
	"SimpleQuest.Resolver.RowApplyWritesOnlyWhatThePlanNames", TestFlags)
bool FQuestResolver_RowApplyWritesOnlyWhatThePlanNames::RunTest(const FString& Parameters)
{
	UDataTable* Table = NewObject<UDataTable>(GetTransientPackage(), TEXT("DT_RowApplyProbe"), RF_Transactional);
	Table->RowStruct = FQuestResolverTestRow::StaticStruct();
	Table->AddToRoot();

	FQuestResolverTestRow Boss;
	Boss.type   = TEXT("step");
	Boss.label  = TEXT("Slay the boss");
	Boss.amount = 7;                       // never mentioned by the source below - must survive
	Table->AddRow(TEXT("kill_boss"), Boss);

	FQuestDataBundle Bundle;
	FQuestDataTable Content;
	AddRow(Content, TEXT("kill_boss"),  { { TEXT("type"), TEXT("step") }, { TEXT("label"), TEXT("Kill the boss") } });
	AddRow(Content, TEXT("talk_smith"), { { TEXT("type"), TEXT("step") }, { TEXT("label"), TEXT("Talk to the smith") } });
	Bundle.TablesByType.Add(TEXT("content"), MoveTemp(Content));

	UQuestImportMapping* Mapping = MakeMapping();

	FQuestInPlacePlan Plan;
	PlanQuestRowsIntoTable(Bundle, *Table, *Mapping, Plan);

	TMap<FString, const FQuestDataRow*> RowsByKey;
	for (const FQuestDataRow& R : Bundle.TablesByType[TEXT("content")].Rows) { RowsByKey.Add(R.Key, &R); }

	FQuestApplyResult Result;
	ApplyQuestRowPlan(*Table, Plan, RowsByKey, Result);

	TestFalse(TEXT("The apply refuses a clean plan"), Result.bRefused);
	TestEqual(TEXT("One row was created"), Result.EntitiesCreated, 1);
	TestTrue(TEXT("Something was written"), Result.ChangedAnything());

	FQuestResolverTestRow* Updated = Table->FindRow<FQuestResolverTestRow>(TEXT("kill_boss"), TEXT("test"), false);
	if (TestNotNull(TEXT("The updated row is still there"), Updated))
	{
		TestEqual(TEXT("The named cell was written"), Updated->label, FString(TEXT("Kill the boss")));
		// The whole point. A source that says nothing about a field is not asserting that it should be cleared.
		TestEqual(TEXT("A field the source never mentioned is untouched"), Updated->amount, 7);
	}

	FQuestResolverTestRow* Created = Table->FindRow<FQuestResolverTestRow>(TEXT("talk_smith"), TEXT("test"), false);
	if (TestNotNull(TEXT("The created row exists"), Created))
	{
		TestEqual(TEXT("...carrying what the source gave it"), Created->label, FString(TEXT("Talk to the smith")));
		// Seeded from FStructOnScope, so an unmentioned field holds the struct default rather than allocation garbage.
		TestEqual(TEXT("...and struct defaults for everything else"), Created->amount, 0);
	}

	Table->RemoveFromRoot();
	return true;
}


// UNDO RESTORES THE TABLE. This exists for exactly one line of the applier: Modify() BEFORE the write rather than after.
// The transaction buffer snapshots at the moment Modify is called, so the wrong order records the already-changed state
// and undo silently restores nothing - which is the live defect in ApplyTagRenamesToLoadedAssets. No other assertion in
// this file would notice a regression putting it back.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_RowApplyUndoRestoresTheTable,
	"SimpleQuest.Resolver.RowApplyUndoRestoresTheTable", TestFlags)
bool FQuestResolver_RowApplyUndoRestoresTheTable::RunTest(const FString& Parameters)
{
	if (!GEditor) { AddError(TEXT("No GEditor - this test cannot verify undo, rather than passing vacuously.")); return false; }

	// RF_Transactional is load-bearing: without it Modify() records nothing and every assertion below would pass for
	// the wrong reason. MakeTransientQuestlineGraph flags its EdGraph the same way.
	UDataTable* Table = NewObject<UDataTable>(GetTransientPackage(), TEXT("DT_RowApplyUndoProbe"), RF_Transactional);
	Table->RowStruct = FQuestResolverTestRow::StaticStruct();
	Table->AddToRoot();

	FQuestResolverTestRow Boss;
	Boss.type  = TEXT("step");
	Boss.label = TEXT("Slay the boss");
	Table->AddRow(TEXT("kill_boss"), Boss);

	FQuestDataBundle Bundle;
	FQuestDataTable Content;
	AddRow(Content, TEXT("kill_boss"), { { TEXT("type"), TEXT("step") }, { TEXT("label"), TEXT("Kill the boss") } });
	Bundle.TablesByType.Add(TEXT("content"), MoveTemp(Content));

	UQuestImportMapping* Mapping = MakeMapping();
	FQuestInPlacePlan Plan;
	PlanQuestRowsIntoTable(Bundle, *Table, *Mapping, Plan);

	TMap<FString, const FQuestDataRow*> RowsByKey;
	for (const FQuestDataRow& R : Bundle.TablesByType[TEXT("content")].Rows) { RowsByKey.Add(R.Key, &R); }

	{
		// The CALLER owns the transaction - the applier deliberately opens none, so this mirrors what the toolkit does.
		FScopedTransaction Transaction(NSLOCTEXT("SimpleQuestTests", "RowApplyUndo", "Write rows"));
		FQuestApplyResult Result;
		ApplyQuestRowPlan(*Table, Plan, RowsByKey, Result);
		TestTrue(TEXT("The apply wrote something"), Result.ChangedAnything());
	}

	// Asserted BEFORE the undo so the test cannot pass by nothing having happened in the first place.
	FQuestResolverTestRow* AfterApply = Table->FindRow<FQuestResolverTestRow>(TEXT("kill_boss"), TEXT("test"), false);
	if (!TestNotNull(TEXT("The row survives the apply"), AfterApply)) { Table->RemoveFromRoot(); return false; }
	TestEqual(TEXT("The apply changed the value"), AfterApply->label, FString(TEXT("Kill the boss")));

	TestTrue(TEXT("The transaction can be undone"), GEditor->UndoTransaction());

	// FindRow again rather than reusing the pointer: undo restores the row map wholesale, so the old allocation is gone.
	FQuestResolverTestRow* AfterUndo = Table->FindRow<FQuestResolverTestRow>(TEXT("kill_boss"), TEXT("test"), false);
	if (TestNotNull(TEXT("The row is back after undo"), AfterUndo))
	{
		TestEqual(TEXT("Undo restored the original value"), AfterUndo->label, FString(TEXT("Slay the boss")));
	}

	Table->RemoveFromRoot();
	return true;
}


// A PLAN CARRYING REFUSALS WRITES NOTHING AT ALL. Half-applying a description already known to be incomplete is the one
// outcome that leaves a studio's table in a state no one planned.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_RowApplyRefusesWholesale,
	"SimpleQuest.Resolver.RowApplyRefusesWholesale", TestFlags)
bool FQuestResolver_RowApplyRefusesWholesale::RunTest(const FString& Parameters)
{
	UDataTable* Table = NewObject<UDataTable>(GetTransientPackage(), TEXT("DT_RowApplyRefuseProbe"), RF_Transactional);
	Table->RowStruct = FQuestResolverTestRow::StaticStruct();
	Table->AddToRoot();

	FQuestResolverTestRow Boss;
	Boss.type  = TEXT("step");
	Boss.label = TEXT("Slay the boss");
	Table->AddRow(TEXT("kill_boss"), Boss);

	// A bound column the destination has no field for - the planner refuses, so the apply must decline everything,
	// including the perfectly writable 'label' change sitting in the same plan.
	UQuestImportMapping* Mapping = MakeMapping();
	AddBinding(*Mapping, TEXT("reward_gold"), TEXT("Amount"));

	FQuestDataBundle Bundle;
	FQuestDataTable Content;
	AddRow(Content, TEXT("kill_boss"), { { TEXT("type"), TEXT("step") }, { TEXT("label"), TEXT("Kill the boss") },
										 { TEXT("reward_gold"), TEXT("50") } });
	Bundle.TablesByType.Add(TEXT("content"), MoveTemp(Content));

	FQuestInPlacePlan Plan;
	PlanQuestRowsIntoTable(Bundle, *Table, *Mapping, Plan);
	TestFalse(TEXT("The plan has no refusals"), Plan.Refusals.IsEmpty());

	TMap<FString, const FQuestDataRow*> RowsByKey;
	for (const FQuestDataRow& R : Bundle.TablesByType[TEXT("content")].Rows) { RowsByKey.Add(R.Key, &R); }

	FQuestApplyResult Result;
	ApplyQuestRowPlan(*Table, Plan, RowsByKey, Result);

	TestTrue(TEXT("The apply refuses"), Result.bRefused);
	TestFalse(TEXT("The refused apply changed something"), Result.ChangedAnything());

	FQuestResolverTestRow* Untouched = Table->FindRow<FQuestResolverTestRow>(TEXT("kill_boss"), TEXT("test"), false);
	if (TestNotNull(TEXT("The row is still there"), Untouched))
	{
		TestEqual(TEXT("...exactly as it was"), Untouched->label, FString(TEXT("Slay the boss")));
	}

	Table->RemoveFromRoot();
	return true;
}

// THE AUTHORED-NAME PATH, which every other test in this file is structurally incapable of reaching. FQuestResolverTestRow
// is NATIVE, and for a C++ struct GetAuthoredNameForField and GetFName are identical - so a resolver that looked columns
// up by the wrong one passed the entire suite and was caught only by a hand-run against the single UserDefinedStruct
// fixture in the repo. That fixture is untracked and cannot be regenerated. This is its replacement.
//
// A Blueprint-authored struct mangles member names with a GUID suffix ("label_2_A1B2..."), while every bundle column
// carries the AUTHORED name. The failure mode is silent: a miss reads as "this column matches no property", which is a
// legitimate thing to say about a column that genuinely has none - so the differ compared NOTHING and reported no
// changes, which looks exactly like agreement.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_ColumnsResolveByAuthoredNameOnBlueprintStructs,
	"SimpleQuest.Resolver.ColumnsResolveByAuthoredNameOnBlueprintStructs", TestFlags)
bool FQuestResolver_ColumnsResolveByAuthoredNameOnBlueprintStructs::RunTest(const FString& Parameters)
{
	UUserDefinedStruct* Struct = FStructureEditorUtils::CreateUserDefinedStruct(
		GetTransientPackage(), TEXT("S_ResolverAuthoredNameProbe"), RF_Transient);
	if (!TestNotNull(TEXT("A Blueprint struct can be created"), Struct)) { return false; }
	Struct->AddToRoot();

	FEdGraphPinType StringType;
	StringType.PinCategory = UEdGraphSchema_K2::PC_String;
	TestTrue(TEXT("A string member can be added"), FStructureEditorUtils::AddVariable(Struct, StringType));

	// Found by TYPE rather than by name, so this depends on nothing about how UE names a fresh member.
	FStrProperty* StringProp = nullptr;
	for (TFieldIterator<FProperty> It(Struct); It; ++It)
	{
		if (FStrProperty* S = CastField<FStrProperty>(*It)) { StringProp = S; break; }
	}
	if (!TestNotNull(TEXT("The string member is reflected"), StringProp)) { Struct->RemoveFromRoot(); return false; }

	const FString Authored = Struct->GetAuthoredNameForField(StringProp);

	// THE FIXTURE'S OWN PRECONDITION, asserted rather than assumed. If UE ever stops mangling, every assertion below
	// would still pass while testing nothing at all - which is precisely the failure this test exists to prevent.
	if (!TestNotEqual(TEXT("A Blueprint struct's property name differs from its authored name"),
		StringProp->GetName(), Authored))
	{
		AddError(TEXT("This fixture no longer exhibits the divergence it was built to cover - the test is inert, not passing."));
		Struct->RemoveFromRoot();
		return false;
	}

	UDataTable* Table = NewObject<UDataTable>(GetTransientPackage(), TEXT("DT_AuthoredNameProbe"), RF_Transactional);
	Table->RowStruct = Struct;
	Table->AddToRoot();

	{
		FStructOnScope Seed(Struct);
		StringProp->SetPropertyValue(StringProp->ContainerPtrToValuePtr<void>(Seed.GetStructMemory()), TEXT("before"));
		Table->AddRow(TEXT("r_one"), Seed.GetStructMemory(), Struct);
	}

	// The bundle names its column the way a SOURCE does - the authored name. Resolving that against the struct is the
	// whole behaviour under test.
	FQuestDataBundle Bundle;
	FQuestDataTable Content;
	FQuestDataRow Row;
	Row.Key = TEXT("r_one");
	Row.Cells.Add(Authored, FQuestDataValue::MakeString(TEXT("after")));
	Content.Columns.Add(Authored);
	Content.Rows.Add(MoveTemp(Row));
	Bundle.TablesByType.Add(TEXT("content"), MoveTemp(Content));

	UQuestImportMapping* Mapping = MakeMapping();

	FQuestInPlacePlan Plan;
	PlanQuestRowsIntoTable(Bundle, *Table, *Mapping, Plan);

	TestTrue(TEXT("Nothing is refused"), Plan.Refusals.IsEmpty());
	// The bug's signature was a WARNING here plus zero changes. Both halves are asserted: an unmatched column would
	// warn, and comparing nothing would report no change.
	TestTrue(TEXT("No column is reported unmatched"), Plan.Warnings.IsEmpty());
	if (TestEqual(TEXT("The row is planned"), Plan.Entries.Num(), 1))
	{
		TestEqual(TEXT("...as an Update"), (int32)Plan.Entries[0].Action, (int32)EQuestNodePlanAction::Update);
		if (TestEqual(TEXT("...with the differing cell detected"), Plan.Entries[0].Changes.Num(), 1))
		{
			TestEqual(TEXT("...named by its AUTHORED name"), Plan.Entries[0].Changes[0].Property, Authored);
			TestEqual(TEXT("...showing what the table holds"), Plan.Entries[0].Changes[0].CurrentText, FString(TEXT("before")));
		}
	}

	// And the applier resolves the same way - it had the identical bug in both of its loops.
	TMap<FString, const FQuestDataRow*> RowsByKey;
	for (const FQuestDataRow& R : Bundle.TablesByType[TEXT("content")].Rows) { RowsByKey.Add(R.Key, &R); }

	FQuestApplyResult Result;
	ApplyQuestRowPlan(*Table, Plan, RowsByKey, Result);
	TestEqual(TEXT("The write lands"), Result.PropertiesWritten, 1);

	if (uint8* const* Written = Table->GetRowMap().Find(TEXT("r_one")))
	{
		TestEqual(TEXT("...into the mangled property behind the authored name"),
			StringProp->GetPropertyValue(StringProp->ContainerPtrToValuePtr<void>(*Written)), FString(TEXT("after")));
	}

	Table->RemoveFromRoot();
	Struct->RemoveFromRoot();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_EdgeQualifierResolvesToPin, "SimpleQuest.Resolver.Plan.EdgeQualifierResolvesToPin", TestFlags)
bool FQuestResolver_EdgeQualifierResolvesToPin::RunTest(const FString& Parameters)
{
	/**
	 * A qualifier is a SELECTOR, not a value. A source authors "activates()" meaning "this node's primary forward pin",
	 * while an edge read back off the graph carries that pin's actual name - so a clean re-import used to report every
	 * wire-bound edge as both a removal and an addition. The two must resolve to the same pin before being compared.
	 * The live edge is built from the pin the node ACTUALLY has rather than from a literal: hard-coding the name would
	 * make this test agree with a future rename instead of noticing it.
	 */
	UQuestlineGraph* Graph = MakeTransientQuestlineGraph();
	UEdGraph* Root = Graph->QuestlineEdGraph;

	UQuestlineNode_Step* From = NewObject<UQuestlineNode_Step>(Root, NAME_None, RF_Transactional);
	From->QuestGuid = FGuid::NewGuid();
	Root->AddNode(From);
	From->PostPlacedNewNode();
	From->AllocateDefaultPins();

	UQuestlineNode_Step* To = NewObject<UQuestlineNode_Step>(Root, NAME_None, RF_Transactional);
	To->QuestGuid = FGuid::NewGuid();
	Root->AddNode(To);
	To->PostPlacedNewNode();
	To->AllocateDefaultPins();

	const UEdGraphPin* Forward = nullptr;
	for (const UEdGraphPin* Pin : From->Pins)
	{
		if (Pin && Pin->Direction == EGPD_Output && Pin->PinType.PinCategory == TEXT("QuestActivation")) { Forward = Pin; break; }
	}
	TestNotNull(TEXT("A content node has a forward activation pin"), Forward);
	if (!Forward) { return false; }

	const FString FromKey = From->QuestGuid.ToString(EGuidFormats::Digits);
	const FString ToKey   = To->QuestGuid.ToString(EGuidFormats::Digits);

	TMap<FString, FString> GuidByKey;
	GuidByKey.Add(FromKey, FromKey);
	GuidByKey.Add(ToKey, ToKey);

	TMap<FString, const UQuestlineNodeBase*> NodeByGuid;
	NodeByGuid.Add(FromKey, From);
	NodeByGuid.Add(ToKey, To);

	const TArray<FQuestDataEdge> Live = { { FromKey, FString::Printf(TEXT("activates(%s)"), *Forward->PinName.ToString()), ToKey } };

	TArray<FQuestDataEdge> Added, Removed;
	const TArray<FQuestDataEdge> Unqualified = { { FromKey, TEXT("activates()"), ToKey } };
	CompareQuestEdges(Unqualified, Live, GuidByKey, NodeByGuid, Added, Removed);
	TestEqual(TEXT("An unqualified selector matches the pin it selects, not a literal empty name"), Added.Num(), 0);
	TestEqual(TEXT("...and reports no removal either"), Removed.Num(), 0);

	// THE DETECTOR HAS TO FAIL ON KNOWN-BAD or the clean result above proves only that the differ went quiet. A wire
	// that genuinely moved must still report, through the same resolution path that just made an unchanged one silent.
	Added.Reset(); Removed.Reset();
	const TArray<FQuestDataEdge> Rewired = { { FromKey, TEXT("activates()"), TEXT("somewhere_else") } };
	CompareQuestEdges(Rewired, Live, GuidByKey, NodeByGuid, Added, Removed);
	TestEqual(TEXT("A real rewire is still one addition"), Added.Num(), 1);
	TestEqual(TEXT("...and one removal"), Removed.Num(), 1);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_EdgeQualifierMatchesOutcomeLabel, "SimpleQuest.Resolver.Plan.EdgeQualifierMatchesOutcomeLabel", TestFlags)
bool FQuestResolver_EdgeQualifierMatchesOutcomeLabel::RunTest(const FString& Parameters)
{
	/**
	 * An outcome pin's NAME is the full gameplay tag, but a studio authors - and the mapping panel offers - the
	 * namespace-stripped label. The differ has to see those as the same wire or a clean re-import reports every
	 * outcome edge as a removal and an addition.
	 * The pin is created directly rather than through a Step: outcome pins are discovered from an objective
	 * BLUEPRINT's K2 nodes, so a real Step needs a content asset, while what the resolver actually reads is just a
	 * QuestOutcome output pin whose FName is a tag. This builds that exact shape with no asset in the way.
	 */
	UQuestlineGraph* Graph = MakeTransientQuestlineGraph();
	UEdGraph* Root = Graph->QuestlineEdGraph;

	UQuestlineNode_Step* From = NewObject<UQuestlineNode_Step>(Root, NAME_None, RF_Transactional);
	From->QuestGuid = FGuid::NewGuid();
	Root->AddNode(From);
	From->PostPlacedNewNode();
	From->AllocateDefaultPins();

	UQuestlineNode_Step* To = NewObject<UQuestlineNode_Step>(Root, NAME_None, RF_Transactional);
	To->QuestGuid = FGuid::NewGuid();
	Root->AddNode(To);
	To->PostPlacedNewNode();
	To->AllocateDefaultPins();

	const FName OutcomeTag(TEXT("SimpleQuest.Outcome.Solved"));
	const UEdGraphPin* OutcomePin = From->CreatePin(EGPD_Output, TEXT("QuestOutcome"), OutcomeTag);
	TestNotNull(TEXT("The outcome pin was created"), OutcomePin);
	if (!OutcomePin) { return false; }

	// The authored form, derived the way the mapping panel derives it. The inequality below is not decoration: if the
	// label ever equalled the pin name, this test would silently be exercising the EXACT-NAME branch and proving
	// nothing about the case it exists for.
	const FString AuthoredLabel = FSimpleQuestEditorUtilities::GetOutcomeLabel(OutcomeTag).ToString();
	TestNotEqual(TEXT("The authored label really does differ from the pin name"), AuthoredLabel, OutcomeTag.ToString());

	const FString FromKey = From->QuestGuid.ToString(EGuidFormats::Digits);
	const FString ToKey   = To->QuestGuid.ToString(EGuidFormats::Digits);

	TMap<FString, FString> GuidByKey;
	GuidByKey.Add(FromKey, FromKey);
	GuidByKey.Add(ToKey, ToKey);

	TMap<FString, const UQuestlineNodeBase*> NodeByGuid;
	NodeByGuid.Add(FromKey, From);
	NodeByGuid.Add(ToKey, To);

	const TArray<FQuestDataEdge> Live     = { { FromKey, FString::Printf(TEXT("outcome(%s)"), *OutcomeTag.ToString()), ToKey } };
	const TArray<FQuestDataEdge> Authored = { { FromKey, FString::Printf(TEXT("outcome(%s)"), *AuthoredLabel),        ToKey } };

	TArray<FQuestDataEdge> Added, Removed;
	CompareQuestEdges(Authored, Live, GuidByKey, NodeByGuid, Added, Removed);
	TestEqual(TEXT("A label-form outcome edge matches the full-tag pin it names"), Added.Num(), 0);
	TestEqual(TEXT("...and reports no removal either"), Removed.Num(), 0);

	// Known-bad: a label naming no pin on this node must NOT quietly match. Without this the test passes just as well
	// against a differ that resolved everything to nothing.
	Added.Reset(); Removed.Reset();
	const TArray<FQuestDataEdge> Wrong = { { FromKey, TEXT("outcome(Nonexistent)"), ToKey } };
	CompareQuestEdges(Wrong, Live, GuidByKey, NodeByGuid, Added, Removed);
	TestEqual(TEXT("An outcome naming no pin is still an addition"), Added.Num(), 1);
	TestEqual(TEXT("...and the real edge is still a removal"), Removed.Num(), 1);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_MixedClassChildrenKeepIndexOrder, "SimpleQuest.Resolver.Reattach.MixedClassChildrenKeepIndexOrder", TestFlags)
bool FQuestResolver_MixedClassChildrenKeepIndexOrder::RunTest(const FString& Parameters)
{
	/**
	 * Every instanced-child fixture in this suite until now used exactly ONE element, so the ordering path was never
	 * exercised at all. Reward order is GRANT ORDER - the codebase's own note calls it the one compiled ordering that
	 * is semantics rather than noise - so a rebuild that returns the right children in the wrong sequence is a real
	 * defect that nothing here could see.
	 * The rows are declared OUT OF ORDER and spread across three per-class tables, which is exactly how they land on
	 * disk: a child row is filed under its own class's stem, so a three-element mixed array is three files. If the
	 * rebuild followed row-encounter order rather than the bracket index, this test fails.
	 */
	UQuestlineNode_Reward* Owner = NewObject<UQuestlineNode_Reward>(GetTransientPackage());

	FQuestDataBundle Bundle;
	{
		FQuestDataTable Loot;
		AddRow(Loot, TEXT("n_reward/Rewards[2]"), { { TEXT("class"), TEXT("LootTableReward") }, { TEXT("RollCount"), TEXT("7") } });
		Bundle.TablesByType.Add(TEXT("loot_table_reward"), MoveTemp(Loot));

		FQuestDataTable Xp;
		AddRow(Xp, TEXT("n_reward/Rewards[0]"), { { TEXT("class"), TEXT("XPReward") }, { TEXT("Amount"), TEXT("11") } });
		Bundle.TablesByType.Add(TEXT("xp_reward"), MoveTemp(Xp));

		FQuestDataTable Amount;
		AddRow(Amount, TEXT("n_reward/Rewards[1]"), { { TEXT("class"), TEXT("AmountReward") }, { TEXT("Amount"), TEXT("22") } });
		Bundle.TablesByType.Add(TEXT("amount_reward"), MoveTemp(Amount));
	}

	TSet<FString> Consumed;
	TArray<FString> Warnings;
	ReattachQuestInstancedChildren(Owner, TEXT("n_reward"), Bundle, Consumed, Warnings);

	TestEqual(TEXT("All three declared children were rebuilt"), Owner->Rewards.Num(), 3);
	if (Owner->Rewards.Num() != 3) { return false; }

	// Class AND value at each slot: class alone would pass if two same-class children swapped.
	const UXPReward* First = Cast<UXPReward>(Owner->Rewards[0].Get());
	const UAmountReward* Second = Cast<UAmountReward>(Owner->Rewards[1].Get());
	const ULootTableReward* Third = Cast<ULootTableReward>(Owner->Rewards[2].Get());

	TestNotNull(TEXT("Index 0 is the XP reward declared as [0]"), First);
	TestNotNull(TEXT("Index 1 is the amount reward declared as [1]"), Second);
	TestNotNull(TEXT("Index 2 is the loot reward declared as [2]"), Third);
	if (First)  { TestEqual(TEXT("...carrying its own restored value"), ReadIntProperty(First,  TEXT("Amount")),     11); }
	if (Second) { TestEqual(TEXT("...carrying its own restored value"), ReadIntProperty(Second, TEXT("Amount")), 22); }
	if (Third)  { TestEqual(TEXT("...carrying its own restored value"), ReadIntProperty(Third,  TEXT("RollCount")),   7); }

	TestEqual(TEXT("Every child row was consumed"), Consumed.Num(), 3);
	TestEqual(TEXT("No warnings on a well-formed rebuild"), Warnings.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_ChildIndicesSortNumerically, "SimpleQuest.Resolver.Reattach.ChildIndicesSortNumerically", TestFlags)
bool FQuestResolver_ChildIndicesSortNumerically::RunTest(const FString& Parameters)
{
	/**
	 * TWELVE elements, because the bug only appears past ten. Child keys are text, and sorted as text "[10]" lands
	 * before "[1]" - ']' is 0x5D, '0' is 0x30 - so a lexicographic order puts the whole teens block in the middle of
	 * the single digits. The reattach parses the bracket to an int and sorts numerically; this is the test that can
	 * tell those two apart, and no existing fixture has more than one element to tell them apart WITH.
	 * Declared shuffled so the sort has to do work rather than accidentally agreeing with insertion order.
	 */
	UQuestlineNode_Reward* Owner = NewObject<UQuestlineNode_Reward>(GetTransientPackage());

	static constexpr int32 Count = 12;
	const int32 DeclareOrder[Count] = { 10, 3, 11, 0, 7, 1, 9, 4, 2, 8, 5, 6 };

	FQuestDataBundle Bundle;
	FQuestDataTable Xp;
	for (int32 i = 0; i < Count; ++i)
	{
		// Amount == the element's own index, so a wrong ORDER is visible as a wrong VALUE at that slot.
		const FString Key    = FString::Printf(TEXT("n_reward/Rewards[%d]"), DeclareOrder[i]);
		const FString Amount = FString::FromInt(DeclareOrder[i]);
		AddRow(Xp, *Key, { { TEXT("class"), TEXT("XPReward") }, { TEXT("Amount"), *Amount } });
	}
	Bundle.TablesByType.Add(TEXT("xp_reward"), MoveTemp(Xp));

	TSet<FString> Consumed;
	TArray<FString> Warnings;
	ReattachQuestInstancedChildren(Owner, TEXT("n_reward"), Bundle, Consumed, Warnings);

	TestEqual(TEXT("All twelve children were rebuilt"), Owner->Rewards.Num(), Count);
	if (Owner->Rewards.Num() != Count) { return false; }

	for (int32 i = 0; i < Count; ++i)
	{
		const UXPReward* At = Cast<UXPReward>(Owner->Rewards[i].Get());
		if (!At) { AddError(FString::Printf(TEXT("Slot %d is not an XPReward"), i)); continue; }
		TestEqual(*FString::Printf(TEXT("Slot %d holds the child declared as [%d]"), i, i), ReadIntProperty(At, TEXT("Amount")), i);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_RefusesDuplicateChildKey, "SimpleQuest.Resolver.Validate.RefusesDuplicateChildKey", TestFlags)
bool FQuestResolver_RefusesDuplicateChildKey::RunTest(const FString& Parameters)
{
	/**
	 * THE KNOWN-BAD FOR THE DUPLICATE-KEY GUARD. Child keys carry an array index minted from the live array length, so
	 * two branches each appending one reward both mint Rewards[1] - and because a child row is filed under its own
	 * CLASS, those two rows land in different files with no textual overlap for a merge to conflict on. The merge is
	 * clean and the corpus is wrong.
	 * Left unguarded the import does not fail: FindQuestChildRow returns the first key match while walking a TMap, so
	 * one reward is built TWICE and the other never, with the array length coincidentally correct.
	 */
	FQuestDataBundle Bundle;

	FQuestDataTable Self;
	AddRow(Self, TEXT("TestLine"), { { TEXT("class"), TEXT("QuestlineGraph") } });
	Bundle.TablesByType.Add(TEXT("questline_graph"), MoveTemp(Self));

	// The SAME key in two per-class tables - the exact shape two independent appends produce.
	FQuestDataTable Xp;
	AddRow(Xp, TEXT("n_reward/Rewards[1]"), { { TEXT("class"), TEXT("XPReward") } });
	Bundle.TablesByType.Add(TEXT("xp_reward"), MoveTemp(Xp));

	FQuestDataTable Amount;
	AddRow(Amount, TEXT("n_reward/Rewards[1]"), { { TEXT("class"), TEXT("AmountReward") } });
	Bundle.TablesByType.Add(TEXT("amount_reward"), MoveTemp(Amount));

	TMap<FString, const FQuestDataRow*> NodeRowsByKey;
	TSet<FString> AllRowKeys;
	FString Error;
	const bool bValid = QuestBundle_Validate(Bundle, NodeRowsByKey, AllRowKeys, Error);

	TestFalse(TEXT("Two rows claiming one key validate"), bValid);
	TestTrue(TEXT("...and the refusal names the offending key"), Error.Contains(TEXT("n_reward/Rewards[1]")));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_ExportMarkerCarriesItsRecipe, "SimpleQuest.Resolver.Export.MarkerCarriesRecipe", TestFlags)
bool FQuestResolver_ExportMarkerCarriesItsRecipe::RunTest(const FString& Parameters)
{
	// The marker is a COMMITTED file that a reader arriving with nothing but the folder has to understand - a build server,
	// a batch validator, a teammate's checkout. It had no coverage at all until this, which is a poor state for a format
	// that lives in other people's repositories and is about to gain a field.
	const FString Dir = FPaths::ProjectIntermediateDir() / TEXT("QuestResolverTests") / TEXT("ExportMarker");
	IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
	IFileManager::Get().MakeDirectory(*Dir, /*Tree*/ true);

	// ROUND TRIP - everything written comes back, the recipe included.
	FQuestExportMarker Written;
	Written.Format      = TEXT("TSV");
	Written.SourceAsset = TEXT("/Game/Quests/QL_Thing.QL_Thing");
	Written.Mapping     = TEXT("/Game/Quests/DA_Recipe.DA_Recipe");
	Written.Files       = { TEXT("content.tsv"), TEXT("edges.tsv") };
	TestTrue(TEXT("Marker written"), WriteQuestExportMarker(Dir, Written));

	FQuestExportMarker ReadBack;
	TestTrue(TEXT("Marker read"), ReadQuestExportMarker(Dir, ReadBack));
	TestEqual(TEXT("The format survives"),      ReadBack.Format,       Written.Format);
	TestEqual(TEXT("The source asset survives"), ReadBack.SourceAsset, Written.SourceAsset);
	TestEqual(TEXT("The Mapping survives"),       ReadBack.Mapping,     Written.Mapping);
	TestEqual(TEXT("The file list survives"),    ReadBack.Files.Num(), Written.Files.Num());
	TestTrue(TEXT("An export claims its folder"), ReadBack.bOwned);

	// A HAND-PLACED marker: provenance without ownership. This is the case the field exists for - a corpus we did not
	// write, describing itself so a reader can find it, while refusing to be overwritten.
	FQuestExportMarker Disclaimed = Written;
	Disclaimed.bOwned = false;
	TestTrue(TEXT("Disclaimed marker written"), WriteQuestExportMarker(Dir, Disclaimed));
	FQuestExportMarker DisclaimedBack;
	TestTrue(TEXT("Disclaimed marker read"), ReadQuestExportMarker(Dir, DisclaimedBack));
	TestFalse(TEXT("A disclaimed folder reads back as owned"), DisclaimedBack.bOwned);
	TestEqual(TEXT("...while still naming its questline"), DisclaimedBack.SourceAsset, Written.SourceAsset);
	TestEqual(TEXT("...and its Mapping"),                   DisclaimedBack.Mapping,     Written.Mapping);

	// A CANONICAL export names no recipe, and blank has to come back blank rather than be guessed at.
	FQuestExportMarker Canonical;
	Canonical.Format      = TEXT("TSV");
	Canonical.SourceAsset = TEXT("/Game/Quests/QL_Thing.QL_Thing");
	TestTrue(TEXT("Canonical marker written"), WriteQuestExportMarker(Dir, Canonical));
	FQuestExportMarker CanonicalBack;
	TestTrue(TEXT("Canonical marker read"), ReadQuestExportMarker(Dir, CanonicalBack));
	TestTrue(TEXT("A canonical export names no Mapping"), CanonicalBack.Mapping.IsEmpty());

	// A MARKER WRITTEN BEFORE RECIPES WERE RECORDED still reads, and reads as canonical. That is the compatibility promise
	// the field was added under, so it is asserted rather than assumed - and it is the arm that would break somebody's
	// existing corpus rather than merely disappoint them.
	const FString Legacy =
		TEXT("# a comment line, which carries no equals sign\n")
		TEXT("Format=TSV\n")
		TEXT("SourceAsset=/Game/Quests/QL_Old.QL_Old\n")
		TEXT("File=content.tsv\n");
	TestTrue(TEXT("Legacy marker written"), FFileHelper::SaveStringToFile(Legacy, *(Dir / GQuestExportMarkerName),
		FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM));
	FQuestExportMarker LegacyBack;
	TestTrue(TEXT("Legacy marker read"), ReadQuestExportMarker(Dir, LegacyBack));
	TestEqual(TEXT("...with its source asset intact"), LegacyBack.SourceAsset, FString(TEXT("/Game/Quests/QL_Old.QL_Old")));
	TestEqual(TEXT("...and its file list intact"),     LegacyBack.Files.Num(), 1);
	TestTrue(TEXT("...and no Mapping, which reads as canonical"), LegacyBack.Mapping.IsEmpty());
	// The compatibility half of the ownership default: a marker predating the field was written by our export, so an
	// absent Owned line must read as OURS. Defaulting the other way would make every existing export folder refuse itself.
	TestTrue(TEXT("...and is still ours to replace"), LegacyBack.bOwned);

	// Left in place when something failed, so the file can be opened rather than reconstructed from assertions.
	if (!HasAnyErrors())
	{
		IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_PlanJsonIsDeterministic, "SimpleQuest.Resolver.Report.PlanJsonIsDeterministic", TestFlags)
bool FQuestResolver_PlanJsonIsDeterministic::RunTest(const FString& Parameters)
{
	// The artifact's entire value is that a build server can diff this commit's run against the last one, so a field that
	// moves between runs turns every diff into noise. RENDERING THE SAME PLAN TWICE WOULD NOT TEST THAT - one TMap iterated
	// twice inside one process usually yields the same order, so an unsorted map passes that version of the test happily.
	// This builds the same CONTENT twice with every collection filled in the OPPOSITE ORDER, which is what a different
	// discovery order, a different map history or a different machine actually hands the renderer.
	auto MakeEntry = [](const FString& Key, const FString& Label, bool bReversed)
	{
		FQuestNodePlanEntry Entry;
		Entry.Key              = Key;
		Entry.Action           = EQuestNodePlanAction::Update;
		Entry.Guid             = Key + TEXT("-guid");
		Entry.ClassName        = TEXT("QuestlineNode_Step");
		Entry.CurrentClassName = TEXT("QuestlineNode_Step");
		Entry.GraphCell        = TEXT("root");
		Entry.CurrentGraphCell = TEXT("root");
		Entry.Label            = Label;

		FQuestPropertyChange First;
		First.Property     = TEXT("Alpha");
		First.Kind         = EQuestPropertyChangeKind::Edit;
		First.CurrentText  = TEXT("1");
		First.IncomingText = TEXT("2");

		FQuestPropertyChange Second;
		Second.Property     = TEXT("Beta");
		Second.Kind         = EQuestPropertyChangeKind::ChildAdded;
		Second.IncomingText = TEXT("new");

		if (bReversed) { Entry.Changes = { Second, First }; }
		else           { Entry.Changes = { First, Second }; }
		return Entry;
	};

	auto MakeItems = [&MakeEntry](bool bReversed)
	{
		FQuestInPlacePlan Plan;
		Plan.Direction          = EQuestPlanDirection::IntoGraph;
		Plan.TargetAssetPath    = TEXT("/Game/Q/QL_Thing.QL_Thing");
		Plan.UntouchedNodeCount = 2;

		const FQuestNodePlanEntry Alpha = MakeEntry(TEXT("n_alpha"), TEXT("Alpha Node"), bReversed);
		const FQuestNodePlanEntry Beta  = MakeEntry(TEXT("n_beta"),  TEXT("Beta Node"),  bReversed);
		if (bReversed) { Plan.Entries = { Beta, Alpha }; } else { Plan.Entries = { Alpha, Beta }; }

		const FQuestDataEdge EdgeOne { TEXT("n_alpha"), TEXT("activates()"), TEXT("n_beta")  };
		const FQuestDataEdge EdgeTwo { TEXT("n_beta"),  TEXT("activates()"), TEXT("n_alpha") };
		if (bReversed) { Plan.AddedEdges = { EdgeTwo, EdgeOne }; Plan.RemovedEdges = { EdgeOne, EdgeTwo }; }
		else           { Plan.AddedEdges = { EdgeOne, EdgeTwo }; Plan.RemovedEdges = { EdgeTwo, EdgeOne }; }

		if (bReversed)
		{
			Plan.Refusals      = { TEXT("refusal two"), TEXT("refusal one") };
			Plan.Warnings      = { TEXT("warning two"), TEXT("warning one") };
			Plan.AmbiguousKeys = { TEXT("k_two"), TEXT("k_one") };
			Plan.LabelByKey.Add(TEXT("n_beta"),  TEXT("Beta Node"));
			Plan.LabelByKey.Add(TEXT("n_alpha"), TEXT("Alpha Node"));
		}
		else
		{
			Plan.Refusals      = { TEXT("refusal one"), TEXT("refusal two") };
			Plan.Warnings      = { TEXT("warning one"), TEXT("warning two") };
			Plan.AmbiguousKeys = { TEXT("k_one"), TEXT("k_two") };
			Plan.LabelByKey.Add(TEXT("n_alpha"), TEXT("Alpha Node"));
			Plan.LabelByKey.Add(TEXT("n_beta"),  TEXT("Beta Node"));
		}

		// A SECOND plan, so the run-level sort is exercised too. Discovery walks a directory, and directory enumeration
		// order is not something a committed artifact may inherit.
		FQuestInPlacePlan Other = Plan;
		Other.TargetAssetPath = TEXT("/Game/Q/QL_Other.QL_Other");

		FQuestPlanRunItem ItemA;
		ItemA.Questline = Plan.TargetAssetPath;
		ItemA.bPlanned  = true;
		ItemA.Plan = Plan;
		ItemA.Source.Folder   = TEXT("thing");
		ItemA.Source.Format   = TEXT("TSV");
		ItemA.Source.RowCount = 7;

		FQuestPlanRunItem ItemB;
		ItemB.Questline = Other.TargetAssetPath;
		ItemB.bPlanned  = true;
		ItemB.Plan = Other;
		ItemB.Source.Folder   = TEXT("other");
		ItemB.Source.Format   = TEXT("TSV");
		ItemB.Source.RowCount = 3;

		// A corpus whose asset does not exist yet: validated, never compared, and carrying NO plan. It goes in the fixture
		// because a status that is never rendered is a status whose ordering was never exercised - and because its empty
		// plan is exactly the shape that would read as "clean" if the status derivation ever lost its middle branch.
		FQuestPlanRunItem ItemC;
		ItemC.Questline = TEXT("/Game/Q/QL_Uncreated.QL_Uncreated");
		ItemC.bPlanned  = false;
		ItemC.Source.Folder   = TEXT("uncreated");
		ItemC.Source.Format   = TEXT("TSV");
		ItemC.Source.RowCount = 11;

		TArray<FQuestPlanRunItem> Items;
		if (bReversed) { Items = { ItemA, ItemC, ItemB }; } else { Items = { ItemB, ItemA, ItemC }; }
		return Items;
	};

	const FString Forward = BuildQuestPlanRunJson(MakeItems(/*bReversed*/ false), TEXT("Data/Quests"), TEXT("refusals"));
	const FString Reverse = BuildQuestPlanRunJson(MakeItems(/*bReversed*/ true),  TEXT("Data/Quests"), TEXT("refusals"));

	// Guard against the DEGENERATE PASS: two empty strings are equal, and so are two renders that dropped everything they
	// were given. An equality test with nothing on either side of it is the easiest green in the world to write by accident.
	TestTrue(TEXT("The render is non-trivial"),        Forward.Len() > 200);
	TestTrue(TEXT("...and states its schema version"), Forward.Contains(TEXT("\"schemaVersion\"")));
	TestTrue(TEXT("...and carries both entries"),      Forward.Contains(TEXT("n_alpha")) && Forward.Contains(TEXT("n_beta")));
	TestTrue(TEXT("...and quarantines its labels"),    Forward.Contains(TEXT("labelByKey")));
	TestTrue(TEXT("...and all three plans"),           Forward.Contains(TEXT("QL_Thing")) && Forward.Contains(TEXT("QL_Other"))
													   && Forward.Contains(TEXT("QL_Uncreated")));

	// The status the empty plan must NOT get. An uncreated corpus and a perfectly-matching asset both render zero entries
	// and zero counts, so this is the one assertion standing between them.
	TestTrue(TEXT("An uncreated corpus reports validated"), Forward.Contains(TEXT("\"status\": \"validated\"")));
	TestTrue(TEXT("...and its row count survives"),         Forward.Contains(TEXT("\"rowCount\": 11")));

	if (Forward != Reverse)
	{
		// Inequality between two multi-KB strings is unreadable, and the one thing worth knowing is WHICH field moved.
		int32 At = 0;
		while (At < Forward.Len() && At < Reverse.Len() && Forward[At] == Reverse[At]) { ++At; }
		const int32 From = FMath::Max(0, At - 80);
		AddInfo(FString::Printf(TEXT("first difference at offset %d"), At));
		AddInfo(FString::Printf(TEXT("  forward: %s"), *Forward.Mid(From, 200)));
		AddInfo(FString::Printf(TEXT("  reverse: %s"), *Reverse.Mid(From, 200)));
	}
	TestEqual(TEXT("Both renders are the same length"),       Forward.Len(), Reverse.Len());
	TestTrue(TEXT("Insertion order never reaches the file"),  Forward == Reverse);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_EnumeratedColumnsUseAuthoredNames,
	"SimpleQuest.Resolver.EnumeratedColumnsUseAuthoredNames", TestFlags)
bool FQuestResolver_EnumeratedColumnsUseAuthoredNames::RunTest(const FString& Parameters)
{
	// The PLANNER matching authored names is covered next door. This covers the other end of the same fact: what the
	// column ENUMERATOR offers a designer to pick from. The two must agree, because a picker that offers a name the
	// planner cannot resolve produces a recipe that refuses every row of the struct it was built against.
	UUserDefinedStruct* Struct = FStructureEditorUtils::CreateUserDefinedStruct(
		GetTransientPackage(), TEXT("S_ResolverEnumeratedNameProbe"), RF_Transient);
	if (!TestNotNull(TEXT("A Blueprint struct can be created"), Struct)) { return false; }
	Struct->AddToRoot();

	FEdGraphPinType StringType;
	StringType.PinCategory = UEdGraphSchema_K2::PC_String;
	TestTrue(TEXT("A string member can be added"), FStructureEditorUtils::AddVariable(Struct, StringType));

	FStrProperty* StringProp = nullptr;
	for (TFieldIterator<FProperty> It(Struct); It; ++It)
	{
		if (FStrProperty* S = CastField<FStrProperty>(*It)) { StringProp = S; break; }
	}
	if (!TestNotNull(TEXT("The string member is reflected"), StringProp)) { Struct->RemoveFromRoot(); return false; }

	const FString Authored = Struct->GetAuthoredNameForField(StringProp);
	const FString Internal = StringProp->GetName();

	// THE FIXTURE'S OWN PRECONDITION, asserted rather than assumed - the same guard the planner-side test carries. If UE
	// ever stops mangling, the assertions below would all pass while distinguishing nothing.
	if (!TestNotEqual(TEXT("A Blueprint struct's property name differs from its authored name"), Internal, Authored))
	{
		AddError(TEXT("This fixture no longer exhibits the divergence it was built to cover - the test is inert, not passing."));
		Struct->RemoveFromRoot();
		return false;
	}

	UDataTable* Table = NewObject<UDataTable>(GetTransientPackage(), TEXT("DT_EnumeratedNameProbe"), RF_Transactional);
	Table->RowStruct = Struct;
	Table->AddToRoot();

	const FQuestSourceColumns Columns = EnumerateDataTableColumns(TSoftObjectPtr<UDataTable>(Table));

	TestTrue(TEXT("The table reads"), Columns.bReadable);
	TestTrue(TEXT("The enumerator offers the AUTHORED name"), Columns.Columns.Contains(FName(*Authored)));
	// The half that would still pass on the old behaviour if only the line above were checked, since a picker could
	// legitimately offer both.
	TestFalse(TEXT("The enumerator offers the internal name"), Columns.Columns.Contains(FName(*Internal)));

	Table->RemoveFromRoot();
	Struct->RemoveFromRoot();
	return true;
}

namespace
{
	UQuestlineGraph* MakeTestQuestlineGraph(UPackage* Package = nullptr)
	{
		UQuestlineGraph* Graph = Package
			? NewObject<UQuestlineGraph>(Package, TEXT("QL_Shape"), RF_Public | RF_Standalone | RF_Transactional)
			: NewObject<UQuestlineGraph>(GetTransientPackage());
		Graph->QuestlineEdGraph = NewObject<UEdGraph>(Graph, NAME_None, RF_Transactional);
		Graph->QuestlineEdGraph->Schema = UQuestlineGraphSchema::StaticClass();
		Graph->QuestlineEdGraph->GetSchema()->CreateDefaultNodesForGraph(*Graph->QuestlineEdGraph);
		return Graph;
	}
}

class FQuestResolver_RejectsUnsafeGraphApply : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestResolver_RejectsUnsafeGraphApply::RunVariant(const FString& Scenario)
{
	auto* Graph = MakeTestQuestlineGraph();
	auto* Root = Graph->QuestlineEdGraph.Get();
	const auto Place = [](UEdGraph* Level, UQuestlineNodeBase* Node)
	{
		Level->AddNode(Node);
		Node->PostPlacedNewNode();
		Node->AllocateDefaultPins();
	};
	const auto EntryOf = [](UEdGraph* Level)
	{
		TArray<UQuestlineNode_Entry*> Entries;
		Level->GetNodesOfClass(Entries);
		return Entries.Num() == 1 ? Entries[0] : nullptr;
	};
	const auto Key = [](const UQuestlineNodeBase* Node)
	{
		return Node->QuestGuid.ToString(EGuidFormats::Digits);
	};

	const bool bReplaceEntry = Scenario == TEXT("ReplaceEntryWithoutDeletion");
	const bool bMove = Scenario == TEXT("MoveAcrossUndeclaredLevel");
	const bool bReroute = Scenario == TEXT("RerouteRoleConflict");
	const bool bProtectedParent = Scenario.StartsWith(TEXT("NestedExit"));
	const bool bRestoreParentPin = Scenario == TEXT("NestedExitRestoresExternalWire");
	FGameplayTag Alternate;
	const FScopedFixtureGameplayTags Tags(TEXT("SimpleQuest"), TEXT("SimpleQuest"),
		{{Alternate, TEXT("SimpleQuest.Outcome.ResolverAlternate")}});
	UQuestlineNode_Quest* Container = nullptr;
	if (!bReplaceEntry)
	{
		Container = NewObject<UQuestlineNode_Quest>(Root, NAME_None, RF_Transactional);
		Place(Root, Container);
	}
	UEdGraph* const StartLevel = bMove ? Container->GetInnerGraph() : Root;
	auto* Step = NewObject<UQuestlineNode_Step>(StartLevel, NAME_None, RF_Transactional);
	Place(StartLevel, Step);
	UEdGraphPin* OldInput = Step->FindPinChecked(TEXT("Activate"));
	UEdGraphPin* OldOutput = nullptr;

	FQuestDataBundle Bundle;
	FQuestDataTable& Content = Bundle.TablesByType.Add(TEXT("content"));
	const auto Declare = [&](const UQuestlineNodeBase* Node, const FString& NewKey)
	{
		AddRow(Content, *NewKey, {{TEXT("graph"), TEXT("root")}, {TEXT("class"), *Node->GetClass()->GetName()}});
	};
	if (!bProtectedParent) Declare(Step, Key(Step));
	UQuestlineNode_Exit* ChangedExit = nullptr;
	if (bReplaceEntry || bMove)
	{
		auto* Entry = EntryOf(StartLevel);
		if (!TestNotNull(TEXT("The schema provides a single Entry for this level"), Entry)) return false;
		OldOutput = Entry->FindPinChecked(TEXT("Entered"));
		if (bReplaceEntry)
		{
			const FString NewKey = FGuid::NewGuid().ToString(EGuidFormats::Digits);
			Declare(Entry, NewKey);
			Bundle.Edges.Add({NewKey, TEXT("activates(Entered)"), Key(Step)});
		}
	}
	else
	{
		auto* Inner = Container->GetInnerGraph();
		auto* Exit = NewObject<UQuestlineNode_Exit>(Inner, NAME_None, RF_Transactional);
		Place(Inner, Exit);
		Exit->OutcomeTag = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
		Container->RebuildOutcomePinsFromInnerGraph();
		OldOutput = Container->FindPinChecked(Exit->OutcomeTag.GetTagName());
		if (bProtectedParent)
		{
			ChangedExit = Exit;
			const FString IncomingOutcome = bRestoreParentPin ? Exit->OutcomeTag.ToString() : Alternate.ToString();
			AddRow(Content, *Key(Exit), {{TEXT("graph"), *Key(Container)},
				{TEXT("class"), *Exit->GetClass()->GetName()}, {TEXT("OutcomeTag"), *IncomingOutcome}});
		}
		else Declare(Container, Key(Container));
		if (bReroute)
		{
			auto* Knot = NewObject<UQuestlineNode_Knot>(Root, NAME_None, RF_Transactional);
			Root->AddNode(Knot);
			Knot->AllocateDefaultPins();
			if (!TestTrue(TEXT("The schema connects the outcome to the reroute"),
				Root->GetSchema()->TryCreateConnection(OldOutput, Knot->FindPinChecked(TEXT("KnotIn"))))) return false;
			OldOutput = Knot->FindPinChecked(TEXT("KnotOut"));
			Step->EnsureDeactivationPinsForAutowire();
			Bundle.Edges.Add({Key(Container), TEXT("outcome@QuestDeactivate(Solved)"), Key(Step)});
		}
		else if (!bProtectedParent)
		{
			Bundle.Edges.Add({Key(Container), TEXT("outcome(Nonexistent)"), Key(Step)});
		}
	}
	if (!TestTrue(TEXT("The graph editor accepts the existing connection"),
		StartLevel->GetSchema()->TryCreateConnection(OldOutput, OldInput))) return false;
	if (bRestoreParentPin)
	{
		ChangedExit->OutcomeTag = Alternate;
		Container->RebuildOutcomePinsFromInnerGraph();
		OldOutput = OldInput->LinkedTo.Num() == 1 ? OldInput->LinkedTo[0] : nullptr;
		if (!TestTrue(TEXT("The unchecked root keeps the physical orphaned wire"), OldOutput && OldOutput->bOrphanedPin)) return false;
	}

	TMap<FString, const FQuestDataRow*> Rows;
	for (const FQuestDataRow& Row : Content.Rows) Rows.Add(Row.Key, &Row);
	FQuestInPlacePlan Plan;
	PlanQuestInPlace(*Graph, Bundle, Rows, {}, Plan);
	FQuestApplyResult Result;
	ApplyQuestPlan(*Graph, Plan, Bundle, Rows, Result, FQuestApplyOptions{});

	const bool bRefused = TestTrue(TEXT("Apply refuses a change that would invalidate the authored graph"),
		Result.bRefused && !Result.ChangedAnything());
	const bool bPreserved = TestTrue(TEXT("The original endpoints and graph still own the wire"),
		StartLevel->Nodes.Contains(Step) && OldInput->LinkedTo.Num() == 1 && OldInput->LinkedTo.Contains(OldOutput));
	const bool bExitPreserved = !bProtectedParent || TestEqual(TEXT("The existing compiled meaning of the wire stays intact"),
		OldInput->LinkedTo.Num() == 1 && OldInput->LinkedTo[0]->bOrphanedPin, bRestoreParentPin);
	return bRefused && bPreserved && bExitPreserved;
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_RejectsUnsafeGraphApply_MissingContainerOutcome, FQuestResolver_RejectsUnsafeGraphApply, "SimpleQuest.Resolver.Apply.RejectsUnsafeGraph.MissingContainerOutcome", TestFlags)
bool FQuestResolver_RejectsUnsafeGraphApply_MissingContainerOutcome::RunTest(const FString&)
{
	return RunVariant(TEXT("MissingContainerOutcome"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_RejectsUnsafeGraphApply_MoveAcrossUndeclaredLevel, FQuestResolver_RejectsUnsafeGraphApply, "SimpleQuest.Resolver.Apply.RejectsUnsafeGraph.MoveAcrossUndeclaredLevel", TestFlags)
bool FQuestResolver_RejectsUnsafeGraphApply_MoveAcrossUndeclaredLevel::RunTest(const FString&)
{
	return RunVariant(TEXT("MoveAcrossUndeclaredLevel"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_RejectsUnsafeGraphApply_NestedExitHidesExternalWire, FQuestResolver_RejectsUnsafeGraphApply, "SimpleQuest.Resolver.Apply.RejectsUnsafeGraph.NestedExitHidesExternalWire", TestFlags)
bool FQuestResolver_RejectsUnsafeGraphApply_NestedExitHidesExternalWire::RunTest(const FString&)
{
	return RunVariant(TEXT("NestedExitHidesExternalWire"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_RejectsUnsafeGraphApply_NestedExitRestoresExternalWire, FQuestResolver_RejectsUnsafeGraphApply, "SimpleQuest.Resolver.Apply.RejectsUnsafeGraph.NestedExitRestoresExternalWire", TestFlags)
bool FQuestResolver_RejectsUnsafeGraphApply_NestedExitRestoresExternalWire::RunTest(const FString&)
{
	return RunVariant(TEXT("NestedExitRestoresExternalWire"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_RejectsUnsafeGraphApply_ReplaceEntryWithoutDeletion, FQuestResolver_RejectsUnsafeGraphApply, "SimpleQuest.Resolver.Apply.RejectsUnsafeGraph.ReplaceEntryWithoutDeletion", TestFlags)
bool FQuestResolver_RejectsUnsafeGraphApply_ReplaceEntryWithoutDeletion::RunTest(const FString&)
{
	return RunVariant(TEXT("ReplaceEntryWithoutDeletion"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_RejectsUnsafeGraphApply_RerouteRoleConflict, FQuestResolver_RejectsUnsafeGraphApply, "SimpleQuest.Resolver.Apply.RejectsUnsafeGraph.RerouteRoleConflict", TestFlags)
bool FQuestResolver_RejectsUnsafeGraphApply_RerouteRoleConflict::RunTest(const FString&)
{
	return RunVariant(TEXT("RerouteRoleConflict"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_ApplyImplicitRoot, "SimpleQuest.Resolver.Apply.ImplicitRootKeepsUnmentionedRows", TestFlags)
bool FQuestResolver_ApplyImplicitRoot::RunTest(const FString&)
{
	auto* Graph = MakeTestQuestlineGraph();
	auto* Root = Graph->QuestlineEdGraph.Get();
	auto* Unmentioned = NewObject<UQuestlineNode_Step>(Root, NAME_None, RF_Transactional);
	Root->AddNode(Unmentioned);
	Unmentioned->PostPlacedNewNode();
	Unmentioned->AllocateDefaultPins();
	FQuestDataBundle Bundle;
	auto& Content = Bundle.TablesByType.Add(TEXT("content"));
	AddRow(Content, TEXT("kill_boss"), {{TEXT("class"), TEXT("QuestlineNode_Step")}, {TEXT("NodeLabel"), TEXT("Boss")}});
	const TMap<FString, const FQuestDataRow*> Rows{{TEXT("kill_boss"), &Content.Rows[0]}};
	FQuestInPlacePlan Plan;
	PlanQuestInPlace(*Graph, Bundle, Rows, {}, Plan);
	FQuestApplyOptions Options;
	Options.bDeleteOrphanedNodes = true;
	FQuestApplyResult Result;
	ApplyQuestPlan(*Graph, Plan, Bundle, Rows, Result, Options);
	auto* Fresh = MakeTestQuestlineGraph();
	TMap<FString, UEdGraphNode*> Nodes;
	TSet<FString> Used;
	TArray<FString> Warnings;
	ImportQuestGraphLevel(Fresh->QuestlineEdGraph, TEXT("root"), Bundle, Rows, Nodes, Used, Warnings);
	TestTrue(TEXT("Fresh and updated graphs agree about the implicit root"), Nodes.Contains(TEXT("kill_boss"))
		&& Nodes.FindRef(TEXT("kill_boss"))->GetGraph() == Fresh->QuestlineEdGraph);
	// A graph named by its own implicit level is invalid before either creation or mutation.
	FQuestDataBundle Recursive;
	AddRow(Recursive.TablesByType.Add(TEXT("questline_graph")), TEXT("self"), {});
	AddRow(Recursive.TablesByType.Add(TEXT("content")), TEXT("root"), {{TEXT("class"), TEXT("QuestlineNode_Quest")}});
	TMap<FString, const FQuestDataRow*> RecursiveRows;
	TSet<FString> Keys;
	FString Error;
	TestTrue(TEXT("A container cannot be its own implicit root"),
		!QuestBundle_Validate(Recursive, RecursiveRows, Keys, Error) && Error.Contains(TEXT("root")));
	return TestTrue(TEXT("A normalized row without a graph field is created in the root"),
		!Result.bRefused && Result.EntitiesCreated == 1)
		&& TestTrue(TEXT("An implicit root never claims an unrelated row for deletion"), Root->Nodes.Contains(Unmentioned));
}

namespace QuestTestFixtures
{
// Load the actual saved package under a temporary identity. The live object must never satisfy this check.
template<class T>
static const T* ReadBack(const T& Source)
{
	const FString PackageName = Source.GetPackage()->GetName();
	UPackage* Copy = CreatePackage(*(TEXT("/Temp/QuestCheck_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	Copy->SetPackageFlags(PKG_ForDiffing);
	FLinkerInstancingContext Instancing;
	Instancing.AddPackageMapping(Source.GetPackage()->GetFName(), Copy->GetFName());
	if (!LoadPackage(Copy, *PackageName, LOAD_None, nullptr, &Instancing)) return nullptr;
	const auto* Saved = FindObjectFast<T>(Copy, Source.GetFName());
	ResetLoaders(Copy);
	return Saved;
}
}

class FQuestResolver_ConditionShape : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Kind);
};

bool FQuestResolver_ConditionShape::RunVariant(const FString& Kind)
{
	const FString ID = TEXT("ConditionShape_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString Mount = TEXT("/Game/SimpleQuestAutomation/") + ID + TEXT("/");
	const FString Directory = FPaths::ConvertRelativePathToFull(FPaths::DiffDir() / ID) + TEXT("/");
	FPackageName::RegisterMountPoint(Mount, Directory);
	ON_SCOPE_EXIT { FPackageName::UnRegisterMountPoint(Mount, Directory); };
	const FString File = Directory / TEXT("QL_Shape.uasset");
	auto* Graph = MakeTestQuestlineGraph(CreatePackage(*(Mount + TEXT("QL_Shape"))));
	Graph->SetQuestlineID(ID);
	ON_SCOPE_EXIT
	{
		ResetLoaders(Graph->GetPackage());
		FAssetRegistryModule::PackageDeleted(Graph->GetPackage());
		IFileManager::Get().Delete(*File);
		IFileManager::Get().DeleteDirectory(*Directory);
	};
	FQuestDataBundle Bundle;
	auto& Content = Bundle.TablesByType.Add(TEXT("content"));
	const FString Type = TEXT("QuestlineNode_Prerequisite") + Kind;
	AddRow(Content, TEXT("join"), {{TEXT("graph"), TEXT("root")}, {TEXT("class"), *Type}, {TEXT("ConditionPinCount"), TEXT("2")}});
	for (const TCHAR* Key : {TEXT("a"), TEXT("b"), TEXT("c")})
	{
		AddRow(Content, Key, {{TEXT("graph"), TEXT("root")}, {TEXT("class"), TEXT("QuestlineNode_PrerequisiteNot")}});
		if (FString(Key) != TEXT("c")) Bundle.Edges.Add({Key, TEXT("feeds-prereq"), TEXT("join")});
	}
	TMap<FString, const FQuestDataRow*> Rows;
	for (const auto& Row : Content.Rows) Rows.Add(Row.Key, &Row);
	const auto Apply = [&](int32 ExpectedWires)
	{
		FQuestInPlacePlan Plan;
		PlanQuestInPlace(*Graph, Bundle, Rows, {}, Plan);
		FQuestApplyResult Result;
		ApplyQuestPlan(*Graph, Plan, Bundle, Rows, Result, FQuestApplyOptions());
		if (Result.bRefused || (ExpectedWires >= 0 && Result.EdgesChanged != ExpectedWires))
			return TestTrue(*(TEXT("Expected planned condition wires: ") + FString::Join(Plan.Refusals, TEXT(", ")) +
				FString::Join(Result.Skipped, TEXT(", "))), false);
		return true;
	};
	if (!Apply(2)) return false;
	Content.Rows[0].Cells.Add(TEXT("ConditionPinCount"), FQuestDataValue::MakeNumber(TEXT("3")));
	Bundle.Edges.Add({TEXT("c"), TEXT("feeds-prereq"), TEXT("join")});
	if (!Apply(1)) return false;
	const auto JoinNode = [&Type](const UQuestlineGraph* Asset) -> UEdGraphNode*
	{
		if (!Asset || !Asset->QuestlineEdGraph) return nullptr;
		for (UEdGraphNode* Node : Asset->QuestlineEdGraph->Nodes)
			if (Node && Node->GetClass()->GetName() == Type) return Node;
		return nullptr;
	};
	const auto Wired = [](const UEdGraphNode* Node)
	{
		const auto* Pin = Node ? Node->FindPin(TEXT("Condition_2")) : nullptr;
		return Pin && Pin->LinkedTo.Num() == 1 && Pin->LinkedTo[0]->LinkedTo.Contains(Pin);
	};
	auto* Found = JoinNode(Graph);
	if (!TestTrue(TEXT("An existing combinator acquired a wired third input"), Wired(Found))) return false;
	Found->ReconstructNode();
	if (!TestTrue(TEXT("Reconstructing the authored shape retains its wire"), Wired(Found)) || !Apply(0)) return false;
	FSavePackageArgs Args;
	Args.TopLevelFlags = RF_Public | RF_Standalone;
	if (!IFileManager::Get().MakeDirectory(*Directory, true) || !UPackage::SavePackage(Graph->GetPackage(), Graph, *File, Args)) return false;
	const auto* Copy = QuestTestFixtures::ReadBack(*Graph);
	if (!TestTrue(TEXT("The third input is wired on a new load from disk"), Copy && Copy != Graph && Wired(JoinNode(Copy)))) return false;

	// Remove the first source, leaving a surviving wire on the input whose index goes away.
	Content.Rows[0].Cells.Add(TEXT("ConditionPinCount"), FQuestDataValue::MakeNumber(TEXT("2")));
	Bundle.Edges.RemoveAt(0);
	if (!Apply(-1)) return false;
	int32 WiredInputs = 0;
	for (auto* Pin : JoinNode(Graph)->Pins)
	{
		if (!TestFalse(TEXT("Shrinking leaves no orphaned pins"), Pin->bOrphanedPin)) return false;
		if (Pin->Direction == EGPD_Input && Pin->LinkedTo.Num() == 1 && Pin->LinkedTo[0]->LinkedTo.Contains(Pin)) ++WiredInputs;
	}
	return TestEqual(TEXT("Both surviving sources are wired"), WiredInputs, 2) && Apply(0);
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_ConditionShape_And, FQuestResolver_ConditionShape, "SimpleQuest.Resolver.Apply.ConditionShape.And", TestFlags)
bool FQuestResolver_ConditionShape_And::RunTest(const FString&)
{
	return RunVariant(TEXT("And"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_ConditionShape_Or, FQuestResolver_ConditionShape, "SimpleQuest.Resolver.Apply.ConditionShape.Or", TestFlags)
bool FQuestResolver_ConditionShape_Or::RunTest(const FString&)
{
	return RunVariant(TEXT("Or"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_CompileRetry, "SimpleQuest.Resolver.Apply.CompileRetry", TestFlags)
bool FQuestResolver_CompileRetry::RunTest(const FString&)
{
	const FString ID = TEXT("Uncompiled_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + ID));
	Fixture.Graph->SetQuestlineID(ID);
	TArray<UQuestlineNode_Step*> Steps;
	Fixture.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	auto* Step = Steps[0];
	Step->QuestGuid = FGuid::NewGuid();
	Step->ObjectiveClass = nullptr;
	const FString Key = Step->QuestGuid.ToString(EGuidFormats::Digits);
	FQuestDataBundle Bundle;
	auto& Content = Bundle.TablesByType.Add(TEXT("content"));
	AddRow(Content, *Key, {{TEXT("class"), TEXT("QuestlineNode_Step")}, {TEXT("DisplayName"), TEXT("Modified")}});
	const TMap<FString, const FQuestDataRow*> Rows{{Key, &Content.Rows[0]}};
	for (int32 Pass = 0; Pass < 2; ++Pass)
	{
		FQuestImportOutcome Out;
		AddExpectedError(TEXT("has no Objective Class assigned"), EAutomationExpectedErrorFlags::Contains, 1);
		PlanQuestInPlace(*Fixture.Graph, Bundle, Rows, {}, Out.Plan);
		QuestImport_ApplyInPlace(*Fixture.Graph, Bundle, Rows, Out);
		if (!TestTrue(TEXT("The edit was applied exactly once"), Out.bApplied && Out.ApplyResult.ChangedAnything() == (Pass == 0))) return false;
		TestFalse(TEXT("Repeating the unchanged source cannot turn a failed compile into success"), Out.ApplyResult.bCompileSucceeded);
	}

	// Repair the imported graph, but leave a compile failure only in its registered caller.
	Step->ObjectiveClass = Steps[1]->ObjectiveClass;
	QuestTestFixtures::FCompileFixture Parent(*(TEXT("/Temp/Caller_") + ID));
	Parent.Graph->SetQuestlineID(TEXT("Caller_") + ID);
	auto* Root = Parent.Graph->QuestlineEdGraph.Get();
	auto* Link = NewObject<UQuestlineNode_LinkedQuestline>(Root, NAME_None, RF_Transactional);
	Link->CreateNewGuid();
	Link->NodeLabel = INVTEXT("Child");
	Link->LinkedGraph = Fixture.Graph;
	Root->AddNode(Link);
	Link->PostPlacedNewNode();
	Link->AllocateDefaultPins();
	TArray<UQuestlineNode_Step*> CallerSteps;
	Root->GetNodesOfClass(CallerSteps);
	CallerSteps[0]->ObjectiveClass = nullptr;
	FAssetRegistryModule::AssetCreated(Parent.Graph);
	ON_SCOPE_EXIT { FAssetRegistryModule::AssetDeleted(Parent.Graph); };
	AddExpectedError(TEXT("has no Objective Class assigned"), EAutomationExpectedErrorFlags::Contains, 2);
	for (int32 Pass = 0; Pass < 2; ++Pass)
	{
		FQuestImportOutcome Out;
		PlanQuestInPlace(*Fixture.Graph, Bundle, Rows, {}, Out.Plan);
		QuestImport_ApplyInPlace(*Fixture.Graph, Bundle, Rows, Out);
		if (!TestTrue(TEXT("A failed caller keeps the import unpublished on retry"),
			Out.bApplied && !Out.ApplyResult.bCompileSucceeded && Out.ApplyResult.GraphsCompiled == 2
			&& Fixture.Graph->LastCompileErrors.IsEmpty() && !Parent.Graph->LastCompileErrors.IsEmpty())) return false;
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_ApplyReportsIdentity, "SimpleQuest.Resolver.Apply.IdentityReport", TestFlags)
bool FQuestResolver_ApplyReportsIdentity::RunTest(const FString&)
{
	const FString ID = TEXT("ApplyIdentity_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + ID));
	auto& Module = ISimpleQuestEditorModule::Get();
	TArray<UQuestlineNode_Step*> Steps;
	Fixture.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	if (Steps.Num() != 2) return false;
	for (UEdGraphNode* Node : Fixture.Graph->QuestlineEdGraph->Nodes)
		if (auto* QuestNode = Cast<UQuestlineNodeBase>(Node)) QuestNode->QuestGuid = FGuid::NewGuid();
	Fixture.Graph->SetQuestlineID(ID + TEXT("Incoming"));
	TMap<FString, FString> Files;
	TArray<FString> Warnings;
	FString Error;
	const FText Original = Steps[0]->DisplayName;
	if (!Module.ExportQuestline(Fixture.Graph, TEXT("JSON"), nullptr, Files, Warnings, Error)) return false;
	Steps[0]->DisplayName = INVTEXT("Edited");
	Fixture.Graph->SetQuestlineID(ID);
	for (int32 Pass = 0; Pass < 2; ++Pass)
	{
		FQuestInPlacePlan Plan, Applied;
		if (!Module.PlanInPlaceImport(Files, TEXT("JSON"), Fixture.Graph, nullptr, false, Plan, Error)
			|| !Module.ApplyInPlaceImport(Files, TEXT("JSON"), Fixture.Graph, nullptr, false, false, Plan, Applied, Error))
		{
			AddError(Error);
			return false;
		}
		if (!TestTrue(TEXT("An applied plan exposes its execution report"), Applied.Execution.IsSet())) return false;
		const auto& Result = Applied.Execution.GetValue();
		TestTrue(TEXT("The preview and execution agree about the skipped ID"),
			Result.Skipped.ContainsByPredicate([&](const FString& Reason)
			{
				return Reason.Contains(TEXT("QuestlineID")) && Plan.Warnings.Contains(Reason) && Applied.Warnings.Contains(Reason);
			}));
		TestTrue(TEXT("Only a changed graph compiles"), Result.bCompileSucceeded && (Result.GraphsCompiled > 0) == (Pass == 0));
		TestEqual(TEXT("Replaying the same input writes nothing"), Result.ChangedAnything(), Pass == 0);
		TestTrue(TEXT("The editable property was applied"), Steps[0]->DisplayName.EqualTo(Original));
		TestEqual(TEXT("Only the identity remains on retry"), Plan.Entries.ContainsByPredicate([](const FQuestNodePlanEntry& Entry)
		{
			return Entry.Changes.ContainsByPredicate([](const FQuestPropertyChange& Change) { return Change.Property == TEXT("DisplayName"); });
		}), Pass == 0);
	}
	return true;
}

class FQuestResolver_PreserveRewardMembership : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Format);
};

bool FQuestResolver_PreserveRewardMembership::RunVariant(const FString& Format)
{
	const FString ID = TEXT("RewardMembership_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + ID));
	Fixture.Graph->SetQuestlineID(ID);
	FGraphNodeCreator<UQuestlineNode_Reward> Creator(*Fixture.Graph->QuestlineEdGraph);
	auto* Owner = Creator.CreateNode();
	Creator.Finalize();
	for (UEdGraphNode* Node : Fixture.Graph->QuestlineEdGraph->Nodes)
	{
		if (auto* QuestNode = Cast<UQuestlineNodeBase>(Node); QuestNode && !QuestNode->QuestGuid.IsValid())
		{
			QuestNode->QuestGuid = FGuid::NewGuid();
		}
	}
	auto* Existing = NewObject<UXPReward>(Owner, NAME_None, RF_Transactional);
	auto* Added = NewObject<UXPReward>(Owner, NAME_None, RF_Transactional);
	Existing->RewardGuid = FGuid::NewGuid();
	Added->RewardGuid = FGuid::NewGuid();
	const auto* Amount = FindFProperty<FIntProperty>(UXPReward::StaticClass(), TEXT("Amount"));
	if (!Amount) return false;
	Amount->SetPropertyValue_InContainer(Added, 20);
	Owner->Rewards = {Existing, Added};
	TMap<FString, FString> Files;
	FString Error;
	TArray<FString> Warnings;
	auto& Module = ISimpleQuestEditorModule::Get();
	if (!TestTrue(TEXT("Export the two rewards using the selected Source Data format"),
		Module.ExportQuestline(Fixture.Graph, Format, nullptr, Files, Warnings, Error))) return false;
	Owner->Rewards.RemoveAt(1);
	Amount->SetPropertyValue_InContainer(Existing, 10);

	const auto Apply = [&](bool bReset)
	{
		FQuestInPlacePlan Reviewed, Applied;
		if (!Module.PlanInPlaceImport(Files, Format, Fixture.Graph, nullptr, bReset, Reviewed, Error))
		{
			AddError(Error);
			return false;
		}
		const FScopedTransaction Transaction(NSLOCTEXT("QuestResolverTests", "ApplyRewardMembership", "Apply reward membership"));
		if (!Module.ApplyInPlaceImport(Files, Format, Fixture.Graph, nullptr, bReset, false, Reviewed, Applied, Error))
		{
			AddError(Error);
			return false;
		}
		for (const FString& Refusal : Applied.Refusals) AddError(Refusal);
		return Applied.Refusals.IsEmpty();
	};
	const auto Matches = [&](int32 Count, int32 ExpectedAmount)
	{
		return Owner->Rewards.Num() == Count && Owner->Rewards[0].Get() == Existing
			&& Amount->GetPropertyValue_InContainer(Existing) == ExpectedAmount
			&& (Count == 1 || (Owner->Rewards[1]->RewardGuid == Added->RewardGuid
				&& Amount->GetPropertyValue_InContainer(Owner->Rewards[1].Get()) == 20));
	};
	if (!TestTrue(TEXT("Apply the exported membership with Preserve"), Apply(false))) return false;
	TestTrue(TEXT("Preserve retains the edited reward object and value"), Matches(2, 10));
	TestTrue(TEXT("Undo retains A10 and removes B20"), GEditor->UndoTransaction() && Matches(1, 10));
	TestTrue(TEXT("Redo retains A10 and restores B20"), GEditor->RedoTransaction() && Matches(2, 10));
	if (!GEditor->UndoTransaction() || !TestTrue(TEXT("Apply the same export with Reset"), Apply(true))) return false;
	TestTrue(TEXT("Reset returns A to zero and restores B20"), Matches(2, 0));
	TestTrue(TEXT("Undo of Reset restores A10"), GEditor->UndoTransaction() && Matches(1, 10));

	UPackage* Package = CreatePackage(*(TEXT("/Temp/") + ID + TEXT("_Blueprint")));
	UBlueprint* BP = FKismetEditorUtilities::CreateBlueprint(AActor::StaticClass(), Package, TEXT("BP_RewardReference"), BPTYPE_Normal);
	FEdGraphPinType Type;
	Type.PinCategory = UEdGraphSchema_K2::PC_Int;
	Type.ContainerType = EPinContainerType::Array;
	const FName ArrayName(TEXT("Amounts"));
	if (!BP || !FBlueprintEditorUtils::AddMemberVariable(BP, ArrayName, Type)) return false;
	FKismetEditorUtilities::CompileBlueprint(BP);
	UObject* Defaults = BP->GeneratedClass->GetDefaultObject();
	Defaults->SetFlags(RF_Transactional);
	const auto* ArrayProperty = FindFProperty<FArrayProperty>(Defaults->GetClass(), ArrayName);
	if (!ArrayProperty) return false;
	const auto Amounts = [&]{ return FScriptArrayHelper(ArrayProperty, ArrayProperty->ContainerPtrToValuePtr<void>(Defaults)); };
	const auto AppendAmount = [&](int32 Value)
	{
		auto Array = Amounts();
		*reinterpret_cast<int32*>(Array.GetRawPtr(Array.AddValue())) = Value;
	};
	const auto NativeMatches = [&](int32 Count)
	{
		auto Array = Amounts();
		return Array.Num() == Count && *reinterpret_cast<const int32*>(Array.GetRawPtr(0)) == 10
			&& (Count == 1 || *reinterpret_cast<const int32*>(Array.GetRawPtr(1)) == 20);
	};
	AppendAmount(10);
	{
		const FScopedTransaction Transaction(NSLOCTEXT("QuestResolverTests", "AddBlueprintArrayValue", "Add Blueprint array value"));
		Defaults->Modify();
		AppendAmount(20);
	}
	TestTrue(TEXT("The native Blueprint edit leaves A10 beside B20"), NativeMatches(2));
	TestTrue(TEXT("Native Undo and SimpleQuest Undo have the same result"), GEditor->UndoTransaction() && NativeMatches(1));
	return TestTrue(TEXT("Native Redo and SimpleQuest Redo have the same result"), GEditor->RedoTransaction() && NativeMatches(2));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_PreserveRewardMembership_JSON, FQuestResolver_PreserveRewardMembership, "SimpleQuest.Resolver.Apply.PreserveRewardMembership.JSON", TestFlags)
bool FQuestResolver_PreserveRewardMembership_JSON::RunTest(const FString&)
{
	return RunVariant(TEXT("JSON"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_PreserveRewardMembership_TSV, FQuestResolver_PreserveRewardMembership, "SimpleQuest.Resolver.Apply.PreserveRewardMembership.TSV", TestFlags)
bool FQuestResolver_PreserveRewardMembership_TSV::RunTest(const FString&)
{
	return RunVariant(TEXT("TSV"));
}

class FQuestResolver_ApplyReviewedBlueprintReward : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Format);
};

bool FQuestResolver_ApplyReviewedBlueprintReward::RunVariant(const FString& Format)
{
	const FString ID = TEXT("ReviewedBlueprintReward_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString Root = TEXT("/Game/SimpleQuestAutomation/") + ID;
	QuestTestFixtures::FCompileFixture Fixture(*(Root / TEXT("QL_Reward")));
	Fixture.Graph->SetQuestlineID(ID);
	const auto CreateRewardClass = [&](const FString& Folder, int32 Default)
	{
		const FString Name = ID + TEXT("_Reward");
		auto* BP = FKismetEditorUtilities::CreateBlueprint(UXPReward::StaticClass(), CreatePackage(*(Root / Folder / Name)),
			*Name, BPTYPE_Normal);
		auto* Class = BP ? BP->GeneratedClass.Get() : nullptr;
		if (Class) FindFProperty<FIntProperty>(Class, TEXT("Amount"))->SetPropertyValue_InContainer(Class->GetDefaultObject(), Default);
		return Class;
	};
	UClass* Class = CreateRewardClass(TEXT("Source"), 50);
	UClass* Other = CreateRewardClass(TEXT("Other"), 99);
	if (!TestTrue(TEXT("The same short class name identifies two distinct Blueprint rewards"), Class && Other && Class != Other
		&& Class->GetName() == Other->GetName() && ResolveQuestBundleClass(Class->GetName()) == nullptr)) return false;
	TestTrue(TEXT("The qualified name resolves to the chosen Blueprint"), ResolveQuestBundleClass(Class->GetPathName()) == Class);
	FGraphNodeCreator<UQuestlineNode_Reward> Creator(*Fixture.Graph->QuestlineEdGraph);
	auto* Owner = Creator.CreateNode();
	Creator.Finalize();
	for (UEdGraphNode* Node : Fixture.Graph->QuestlineEdGraph->Nodes)
		if (auto* QuestNode = Cast<UQuestlineNodeBase>(Node); QuestNode && !QuestNode->QuestGuid.IsValid()) QuestNode->QuestGuid = FGuid::NewGuid();
	auto* Existing = NewObject<UXPReward>(Owner, Class, NAME_None, RF_Transactional);
	auto* Added = NewObject<UXPReward>(Owner, NAME_None, RF_Transactional);
	Existing->RewardGuid = FGuid::NewGuid();
	Added->RewardGuid = FGuid::NewGuid();
	const auto* Amount = FindFProperty<FIntProperty>(Class, TEXT("Amount"));
	Amount->SetPropertyValue_InContainer(Existing, 50);
	Amount->SetPropertyValue_InContainer(Added, 20);
	Owner->Rewards = {Existing, Added};

	const FString Dir = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Automation") / ID);
	auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	ON_SCOPE_EXIT
	{
		Editors->CloseAllEditorsForAsset(Fixture.Graph);
		FQuestPlanBroker::Get().Clear(Fixture.Graph->GetPathName());
		IFileManager::Get().DeleteDirectory(*Dir, false, true);
	};
	IFileManager::Get().MakeDirectory(*Dir, true);
	const auto Export = [&](bool bVerifyClass)
	{
		TMap<FString, FString> Files;
		FString Error;
		TArray<FString> Warnings;
		if (!ISimpleQuestEditorModule::Get().ExportQuestline(Fixture.Graph, Format, nullptr, Files, Warnings, Error)) return false;
		bool bContainsClass = false;
		for (const auto& [Name, Text] : Files)
		{
			bContainsClass |= Text.Contains(Class->GetPathName());
			if (!FFileHelper::SaveStringToFile(Text, *(Dir / Name))) return false;
		}
		return !bVerifyClass || TestTrue(TEXT("The export contains the qualified Blueprint class"), bContainsClass);
	};
	if (!Export(true)) return false;
	Owner->Rewards.SetNum(1);
	Amount->SetPropertyValue_InContainer(Existing, 75);
	if (!Editors->OpenEditorForAsset(Fixture.Graph)) return false;
	auto* Editor = static_cast<FQuestlineGraphEditor*>(Editors->FindEditorForAsset(Fixture.Graph, false));
	if (!Editor) return false;
	const auto Apply = FQuestlineGraphEditorCommands::Get().ApplyImportPlan.ToSharedRef();
	const auto RunApply = [&] { return Editor->GraphEditorCommands->TryExecuteAction(Apply); };
	const FString Command = FString::Printf(TEXT("SimpleQuest.ImportQuestline \"%s\" --format=%s --in-place=%s --reset-absent"),
		*Dir, *Format, *Fixture.Graph->GetPathName());
	const auto Plan = [&] { return FQuestPlanBroker::Get().Find(Fixture.Graph->GetPathName()); };
	const auto Matches = [&](int32 Count, int32 A, int32 B = 0)
	{
		return Owner->Rewards.Num() == Count && Owner->Rewards[0].Get() == Existing
			&& Existing->GetClass() == Class && Amount->GetPropertyValue_InContainer(Existing) == A
			&& (Count < 2 || (Owner->Rewards[1]->RewardGuid == Added->RewardGuid
				&& Amount->GetPropertyValue_InContainer(Owner->Rewards[1]) == B));
	};
	if (!TestTrue(TEXT("The native console publishes a plan with Reset"), IConsoleManager::Get().ProcessUserConsoleInput(*Command, *GLog, nullptr)
		&& Plan() && Plan()->Error.IsEmpty() && Plan()->Plan.bResetAbsentRequested)) return false;
	if (!TestTrue(TEXT("Apply uses the reviewed policy and the qualified Blueprint's inherited default"), RunApply() && Matches(2, 50, 20))) return false;
	if (!TestTrue(TEXT("Undo restores the edited reward with the same GUID and class"), GEditor->UndoTransaction() && Matches(1, 75))) return false;
	if (!TestTrue(TEXT("Redo restores the inherited Blueprint default"), GEditor->RedoTransaction() && Matches(2, 50, 20))) return false;
	if (!GEditor->UndoTransaction() || !IConsoleManager::Get().ProcessUserConsoleInput(*Command, *GLog, nullptr)) return false;
	Amount->SetPropertyValue_InContainer(Existing, 50);
	Amount->SetPropertyValue_InContainer(Added, 25);
	Owner->Rewards.Add(Added);
	const bool bNewExport = Export(false);
	Owner->Rewards.SetNum(1);
	Amount->SetPropertyValue_InContainer(Existing, 75);
	if (!bNewExport || !TestTrue(TEXT("A changed source refreshes the preview without changing the graph"),
		RunApply() && Plan() && Plan()->Error.IsEmpty() && Matches(1, 75))) return false;
	return TestTrue(TEXT("The next Apply runs the revised plan with the same Reset policy"),
		RunApply() && Matches(2, 50, 25));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_ApplyReviewedBlueprintReward_JSON, FQuestResolver_ApplyReviewedBlueprintReward, "SimpleQuest.Resolver.Apply.ReviewedBlueprintReward.JSON", TestFlags)
bool FQuestResolver_ApplyReviewedBlueprintReward_JSON::RunTest(const FString&)
{
	return RunVariant(TEXT("JSON"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_ApplyReviewedBlueprintReward_TSV, FQuestResolver_ApplyReviewedBlueprintReward, "SimpleQuest.Resolver.Apply.ReviewedBlueprintReward.TSV", TestFlags)
bool FQuestResolver_ApplyReviewedBlueprintReward_TSV::RunTest(const FString&)
{
	return RunVariant(TEXT("TSV"));
}

class FQuestResolver_ApplyReviewedRootReward : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestResolver_ApplyReviewedRootReward::RunVariant(const FString& Scenario)
{
	const bool bMemory = Scenario.StartsWith(TEXT("Memory"));
	const FString Format = bMemory ? Scenario.Mid(6) : Scenario;
	const FString ID = TEXT("ReviewedRootReward_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Game/SimpleQuestAutomation/") + ID + TEXT("/QL_Root")));
	Fixture.Graph->SetQuestlineID(ID);
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	FGraphNodeCreator<UQuestlineNode_Exit> ExitCreator(*Fixture.Graph->QuestlineEdGraph);
	ExitCreator.CreateNode()->OutcomeTag = Solved;
	ExitCreator.Finalize();
	for (UEdGraphNode* Node : Fixture.Graph->QuestlineEdGraph->Nodes)
		if (auto* QuestNode = Cast<UQuestlineNodeBase>(Node); QuestNode && !QuestNode->QuestGuid.IsValid()) QuestNode->QuestGuid = FGuid::NewGuid();
	auto& Rewards = Fixture.Graph->QuestlineRewards.FindOrAdd(Solved).Rewards;
	const auto* Amount = FindFProperty<FIntProperty>(UXPReward::StaticClass(), TEXT("Amount"));
	const auto AddReward = [&](int32 Value)
	{
		auto* Reward = NewObject<UXPReward>(Fixture.Graph, NAME_None, RF_Transactional);
		Reward->RewardGuid = FGuid::NewGuid();
		Amount->SetPropertyValue_InContainer(Reward, Value);
		Rewards.Add(Reward);
		return Reward;
	};
	auto* A = AddReward(10);
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture.Graph)) return false;
	TMap<FString, FString> Files;
	TArray<FString> Warnings;
	FString Error;
	auto& Module = ISimpleQuestEditorModule::Get();
	if (!Module.ExportQuestline(Fixture.Graph, Format, nullptr, Files, Warnings, Error)) return false;
	if (bMemory)
	{
		auto* B = AddReward(20);
		FQuestInPlacePlan Reviewed, Applied;
		if (!Module.PlanInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, Reviewed, Error)) return false;
		auto* C = AddReward(200);
		if (!TestTrue(TEXT("Public Apply refuses a target changed after review without deleting the extra reward"),
			!Module.ApplyInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, false, Reviewed, Applied, Error)
			&& Error.Contains(TEXT("changed after review")) && Rewards.Num() == 3 && Rewards[1] == B && Rewards[2] == C)) return false;
		Error.Reset();
		if (!Module.PlanInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, Reviewed, Error)) return false;
		{
			const FScopedTransaction Transaction(INVTEXT("Apply a freshly reviewed reward removal"));
			if (!Module.ApplyInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, false, Reviewed, Applied, Error)) return false;
		}
		const auto RewardsNow = [&]() -> const TArray<TObjectPtr<UQuestRewardBase>>&
		{
			return Fixture.Graph->QuestlineRewards.FindChecked(Solved).Rewards;
		};
		return TestTrue(TEXT("The refreshed plan applies in the caller's transaction"), RewardsNow().Num() == 1 && RewardsNow()[0] == A)
			&& TestTrue(TEXT("Undo restores both reviewed removals"), GEditor->UndoTransaction() && RewardsNow().Num() == 3
				&& RewardsNow()[1]->RewardGuid == B->RewardGuid && RewardsNow()[2]->RewardGuid == C->RewardGuid);
	}
	const FString Dir = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Automation") / ID);
	auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	ON_SCOPE_EXIT
	{
		Editors->CloseAllEditorsForAsset(Fixture.Graph);
		FQuestPlanBroker::Get().Clear(Fixture.Graph->GetPathName());
		IFileManager::Get().DeleteDirectory(*Dir, false, true);
	};
	IFileManager::Get().MakeDirectory(*Dir, true);
	for (const auto& [Name, Contents] : Files)
		if (!FFileHelper::SaveStringToFile(Contents, *(Dir / Name))) return false;
	auto* B = AddReward(20);
	const FGuid AID = A->RewardGuid;
	const FGuid BID = B->RewardGuid;
	if (!Editors->OpenEditorForAsset(Fixture.Graph)) return false;
	auto* Editor = static_cast<FQuestlineGraphEditor*>(Editors->FindEditorForAsset(Fixture.Graph, false));
	if (!Editor) return false;
	const auto Apply = FQuestlineGraphEditorCommands::Get().ApplyImportPlan.ToSharedRef();
	const auto RunApply = [&] { return Editor->GraphEditorCommands->TryExecuteAction(Apply); };
	const FString Command = FString::Printf(TEXT("SimpleQuest.ImportQuestline \"%s\" --format=%s --in-place=%s"),
		*Dir, *Format, *Fixture.Graph->GetPathName());
	const auto ShowsRemoval = [&](const TCHAR* Value)
	{
		const auto* Plan = FQuestPlanBroker::Get().Find(Fixture.Graph->GetPathName());
		if (!Plan || !Plan->Error.IsEmpty()) return false;
		for (const FQuestNodePlanEntry& Entry : Plan->Plan.Entries)
			if (Entry.Changes.ContainsByPredicate([&](const FQuestPropertyChange& Change)
			{
				return Change.Kind == EQuestPropertyChangeKind::ChildRemoved && Change.CurrentText.EndsWith(Value);
			})) return true;
		return false;
	};
	const auto Matches = [&](int32 ExpectedCount, int32 ExpectedAmount = 0)
	{
		const auto* Set = Fixture.Graph->QuestlineRewards.Find(Solved);
		return Set && Set->Rewards.Num() == ExpectedCount && Set->Rewards[0]->RewardGuid == AID
			&& Amount->GetPropertyValue_InContainer(Set->Rewards[0]) == 10
			&& (ExpectedCount == 1 || (Set->Rewards[1]->RewardGuid == BID
				&& Amount->GetPropertyValue_InContainer(Set->Rewards[1]) == ExpectedAmount));
	};
	if (!TestTrue(TEXT("The initial plan shows the authored reward and its current amount"),
		IConsoleManager::Get().ProcessUserConsoleInput(*Command, *GLog, nullptr) && ShowsRemoval(TEXT("Amount=20)")))) return false;
	{
		const FScopedTransaction Transaction(INVTEXT("Change the reviewed reward"));
		B->Modify();
		Amount->SetPropertyValue_InContainer(B, 200);
	}
	return TestTrue(TEXT("First Apply refreshes the reviewed removal to the current amount"),
		RunApply() && Matches(2, 200) && ShowsRemoval(TEXT("Amount=200)")))
		&& TestTrue(TEXT("The refreshed preview created no intervening undo record"), GEditor->UndoTransaction() && Matches(2, 20))
		&& GEditor->RedoTransaction() && Matches(2, 200)
		&& TestTrue(TEXT("A reviewed Apply removes B and preserves A's identity"), RunApply() && Matches(1))
		&& TestTrue(TEXT("Undo restores B's edited amount and original identity"), GEditor->UndoTransaction() && Matches(2, 200))
		&& TestTrue(TEXT("Redo removes only B"), GEditor->RedoTransaction() && Matches(1));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_ApplyReviewedRootReward_JSON, FQuestResolver_ApplyReviewedRootReward, "SimpleQuest.Resolver.Apply.ReviewedRootReward.JSON", TestFlags)
bool FQuestResolver_ApplyReviewedRootReward_JSON::RunTest(const FString&)
{
	return RunVariant(TEXT("JSON"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_ApplyReviewedRootReward_MemoryJSON, FQuestResolver_ApplyReviewedRootReward, "SimpleQuest.Resolver.Apply.ReviewedRootReward.MemoryJSON", TestFlags)
bool FQuestResolver_ApplyReviewedRootReward_MemoryJSON::RunTest(const FString&)
{
	return RunVariant(TEXT("MemoryJSON"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_ApplyReviewedRootReward_MemoryTSV, FQuestResolver_ApplyReviewedRootReward, "SimpleQuest.Resolver.Apply.ReviewedRootReward.MemoryTSV", TestFlags)
bool FQuestResolver_ApplyReviewedRootReward_MemoryTSV::RunTest(const FString&)
{
	return RunVariant(TEXT("MemoryTSV"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_ApplyReviewedRootReward_TSV, FQuestResolver_ApplyReviewedRootReward, "SimpleQuest.Resolver.Apply.ReviewedRootReward.TSV", TestFlags)
bool FQuestResolver_ApplyReviewedRootReward_TSV::RunTest(const FString&)
{
	return RunVariant(TEXT("TSV"));
}

class FQuestObserverRenamePreservesSubscriptions : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestObserverRenamePreservesSubscriptions::RunVariant(const FString& Scenario)
{
	const bool bSeparateObservers = Scenario.StartsWith(TEXT("Independent"));
	const bool bGiver = Scenario.Contains(TEXT("SCSGiver"));
	const bool bSourceFirst = Scenario.EndsWith(TEXT("First"));
	const bool bMixed = Scenario.Contains(TEXT("Mixed"));
	const bool bPlainFactObserver = Scenario.EndsWith(TEXT("FactObserver")) || (bSeparateObservers && !bMixed);
	const bool bCold = Scenario.StartsWith(TEXT("Unloaded")) || Scenario.StartsWith(TEXT("IndependentCold"));
	const bool bChain = Scenario.EndsWith(TEXT("Chain"));
	const bool bCheckFacts = bPlainFactObserver || bMixed;
	const FString ID = TEXT("ObservedRename_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + ID));
	Fixture.Graph->SetQuestlineID(ID);
	TArray<UQuestlineNode_Step*> Steps;
	Fixture.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	if (Steps.IsEmpty()) return false;
	auto* Step = Steps[0];
	Step->QuestGuid = FGuid::NewGuid();
	if (bGiver)
	{
		if (!TestTrue(TEXT("Two steps define independent offers"), Steps.Num() == 2)) return false;
		Steps[1]->QuestGuid = FGuid::NewGuid();
	}
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture.Graph)) return false;
	const FGameplayTag Old = FSimpleQuestEditorUtilities::FindCompiledTagForNode(Step);
	if (!Old.IsValid()) return false;
	const FString NewName = Fixture.Graph->GetCompiledIdentityTag().ToString() + TEXT(".Renamed");
	FGameplayTag New;
	const FScopedFixtureGameplayTags Destination(TEXT("SimpleQuest"), TEXT("SimpleQuest"), {{New, *NewName}});
	ON_SCOPE_EXIT { FSimpleQuestEditorUtilities::RemoveGameplayTagRedirects({Old.GetTagName()}); };
	ON_SCOPE_EXIT { if (bChain) FSimpleQuestEditorUtilities::RemoveGameplayTagRedirects({New.GetTagName()}); };
	const FString BlueprintPackage = TEXT("/Game/SimpleQuestAutomation/") + ID + TEXT("/BP_Observer");
	const FSoftObjectPath BlueprintPath(BlueprintPackage + TEXT(".BP_Observer"));
	const FString Filename = FPackageName::LongPackageNameToFilename(BlueprintPackage, FPackageName::GetAssetPackageExtension());
	UPackage* Package = CreatePackage(*BlueprintPackage);
	auto* Blueprint = FKismetEditorUtilities::CreateBlueprint(AActor::StaticClass(), Package, TEXT("BP_Observer"), BPTYPE_Normal);
	if (!Blueprint || !Blueprint->SimpleConstructionScript) return false;
	UClass* ObserverClass = bPlainFactObserver ? USimpleCoreObserverComponent::StaticClass() : UQuestObserverComponent::StaticClass();
	if (bGiver) ObserverClass = UQuestGiverComponent::StaticClass();
	auto* Node = Blueprint->SimpleConstructionScript->CreateNode(ObserverClass, TEXT("QuestObserver"));
	Blueprint->SimpleConstructionScript->AddNode(Node);
	USCS_Node* SiblingNode = nullptr;
	if (bSeparateObservers)
	{
		SiblingNode = Blueprint->SimpleConstructionScript->CreateNode(ObserverClass, TEXT("OtherObserver"));
		Blueprint->SimpleConstructionScript->AddNode(SiblingNode);
	}
	FKismetEditorUtilities::CompileBlueprint(Blueprint);
	auto* Component = Cast<USimpleCoreObserverComponent>(Node->ComponentTemplate);
	if (!Component) return false;
	FObservedQuestEventSettings Started, Completed;
	Started.bObserveStarted = true;
	Started.bObserveCompleted = false;
	Completed.bObserveStarted = false;
	Completed.bObserveCompleted = true;
	if (auto* QuestObserver = Cast<UQuestObserverComponent>(Component))
	{
		QuestObserver->AddObservedTag(Old, Started);
		if (!bMixed) QuestObserver->AddObservedTag(New, Completed);
	}
	FObservedFactSettings Added, Removed;
	Added.bObserveAdded = true;
	Added.bObserveRemoved = false;
	Added.Routing = FSignalRoutingDefaults::ExactOnly;
	Removed.bObserveAdded = false;
	Removed.bObserveRemoved = true;
	Removed.Routing = FSignalRoutingDefaults::HierarchicalSubscribe;
	auto* Sibling = SiblingNode ? Cast<USimpleCoreObserverComponent>(SiblingNode->ComponentTemplate) : nullptr;
	if (bSeparateObservers && !TestNotNull(TEXT("The sibling component owns its own subscriptions"), Sibling)) return false;
	if (auto* QuestSibling = Cast<UQuestObserverComponent>(Sibling)) QuestSibling->AddObservedTag(New, Completed);
	if (bCheckFacts)
	{
		Component->AddObservedFact(Old, Added);
		(bSeparateObservers ? Sibling : Component)->AddObservedFact(New, Removed);
	}
	const auto HasSettings = [](const USimpleCoreObserverComponent* Observer, FGameplayTag Key, const FObservedFactSettings& Expected)
	{
		const FObservedFactSettings* Settings = Observer ? Observer->GetObservedFacts().Find(Key) : nullptr;
		return Settings && Settings->bObserveAdded == Expected.bObserveAdded
			&& Settings->bObserveRemoved == Expected.bObserveRemoved && Settings->Routing == Expected.Routing;
	};
	const auto GetComponent = [](const UBlueprint* Asset, FName Name) -> USimpleCoreObserverComponent*
	{
		const USCS_Node* SCSNode = Asset && Asset->SimpleConstructionScript ? Asset->SimpleConstructionScript->FindSCSNode(Name) : nullptr;
		return SCSNode ? Cast<USimpleCoreObserverComponent>(SCSNode->ComponentTemplate) : nullptr;
	};
	FGameplayTag UnrelatedOffer;
	const auto OrderedOffers = [&](FGameplayTag Expected)
	{
		return bSourceFirst ? TArray<FGameplayTag>{Expected, UnrelatedOffer} : TArray<FGameplayTag>{UnrelatedOffer, Expected};
	};
	const auto CheckOffers = [&](const UBlueprint* Asset, FGameplayTag Expected)
	{
		if (!bGiver) return;
		const auto* FirstGiver = Cast<UQuestGiverComponent>(GetComponent(Asset, TEXT("QuestObserver")));
		const auto* DirectGiver = Cast<UQuestGiverComponent>(GetComponent(Asset, TEXT("OtherObserver")));
		const TArray<FGameplayTag> Direct{New};
		TestTrue(*FString::Printf(TEXT("SCS offers on %s follow %s in authored order"), *GetNameSafe(Asset), *Expected.ToString()),
			FirstGiver && FirstGiver->GetOfferOrder() == OrderedOffers(Expected)
			&& FirstGiver->GetQuestTagsToGive().GetGameplayTagArray() == FirstGiver->GetOfferOrder());
		TestTrue(TEXT("The independent SCS giver keeps its direct destination"),
			DirectGiver && DirectGiver->GetOfferOrder() == Direct);
	};
	if (bGiver)
	{
		UnrelatedOffer = FSimpleQuestEditorUtilities::FindCompiledTagForNode(Steps[1]);
		if (!TestTrue(TEXT("A distinct second quest is available"), UnrelatedOffer.IsValid()
			&& UnrelatedOffer != Old && UnrelatedOffer != New)) return false;
		FGameplayTagContainer Offers;
		Offers.AddTag(bSourceFirst ? Old : UnrelatedOffer);
		Offers.AddTag(bSourceFirst ? UnrelatedOffer : Old);
		CastChecked<UQuestGiverComponent>(Component)->AddTagsToGive(Offers);
		CastChecked<UQuestGiverComponent>(Sibling)->AddTagsToGive(FGameplayTagContainer(New));
		CheckOffers(Blueprint, Old);
		if (HasAnyErrors()) return false;
	}
	const auto SaveBlueprintAsset = [&](UBlueprint& Asset)
	{
		FSavePackageArgs Args;
		Args.TopLevelFlags = RF_Public | RF_Standalone;
		if (!UPackage::SavePackage(Asset.GetPackage(), &Asset, *Filename, Args)) return false;
		FAssetRegistryModule::GetRegistry().ScanFilesSynchronous({FPaths::ConvertRelativePathToFull(Filename)}, true);
		Asset.GetPackage()->SetDirtyFlag(false);
		return true;
	};
	ON_SCOPE_EXIT
	{
		if (UPackage* Current = FindPackage(nullptr, *BlueprintPackage))
		{
			ResetLoaders(Current);
			FAssetRegistryModule::PackageDeleted(Current);
			Current->SetDirtyFlag(false);
		}
		IFileManager::Get().Delete(*Filename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename));
	};
	if (bCold)
	{
		FAssetRegistryModule::AssetCreated(Blueprint);
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
		if (!SaveBlueprintAsset(*Blueprint)) return false;
		TStrongObjectPtr<UQuestlineGraph> KeepGraph(Fixture.Graph);
		const TArray<UPackage*> Packages{Package};
		UPackageTools::FUnloadPackageParams Unload(Packages);
		Unload.bResetTransBuffer = false;
		Blueprint = nullptr;
		Node = nullptr;
		Component = nullptr;
		Sibling = nullptr;
		if (!TestTrue(TEXT("The authored subscriptions are genuinely cold at compile time"),
			UPackageTools::UnloadPackages(Unload) && BlueprintPath.ResolveObject() == nullptr)) return false;
	}
	if (bSeparateObservers)
	{
		auto& Module = ISimpleQuestEditorModule::Get();
		const auto Rename = [&](FText Label)
		{
			TMap<FString, FString> Files;
			TArray<FString> Warnings;
			FString Error;
			const FText Previous = Step->NodeLabel;
			Step->NodeLabel = MoveTemp(Label);
			const bool bExported = Module.ExportQuestline(Fixture.Graph, TEXT("TSV"), nullptr, Files, Warnings, Error);
			Step->NodeLabel = Previous;
			FQuestInPlacePlan Reviewed, Applied;
			if (!bExported || !Module.PlanInPlaceImport(Files, TEXT("TSV"), Fixture.Graph, nullptr, false, Reviewed, Error)) return false;
			const FScopedTransaction Transaction(INVTEXT("Migrate an observer subscription"));
			return Module.ApplyInPlaceImport(Files, TEXT("TSV"), Fixture.Graph, nullptr, false, false, Reviewed, Applied, Error);
		};
		const bool bDeferred = Scenario.StartsWith(TEXT("IndependentDeferredMixed"));
		const bool bRemoveSource = Scenario.EndsWith(TEXT("RemovedSource"));
		const FString TagConfig = QuestPublication::ConfigDir() / TEXT("DefaultGameplayTags.ini");
		auto& Platform = FPlatformFileManager::Get().GetPlatformFile();
		const bool bOriginalReadOnly = Platform.IsReadOnly(*TagConfig);
		ON_SCOPE_EXIT { if (bDeferred) Platform.SetReadOnly(*TagConfig, bOriginalReadOnly); };
		if (bDeferred)
		{
			if (!TestTrue(TEXT("Temporarily make the tag config read-only"), Platform.SetReadOnly(*TagConfig, true))) return false;
			AddExpectedMessagePlain(TEXT("WriteGameplayTagRedirects: failed to write"), EAutomationExpectedMessageFlags::Contains, 1);
		}
		if (!TestTrue(TEXT("Independent observers can subscribe to the same destination"), Rename(INVTEXT("Renamed")))) return false;
		if (bCold)
		{
			if (!TestNull(TEXT("Publication leaves the original Blueprint unloaded"), BlueprintPath.ResolveObject())) return false;
			Blueprint = Cast<UBlueprint>(BlueprintPath.TryLoad());
			if (!TestTrue(TEXT("Opening after publication does not modify the authored package"), Blueprint && !Blueprint->GetPackage()->IsDirty())) return false;
		}
		const auto KeysMatch = [&](const UBlueprint* Asset, FGameplayTag A, FGameplayTag B)
		{
			// Keep the existing independent fact maps as controls. An offer failure must not skip Save and readback.
			CheckOffers(Asset, A);
			const auto* First = GetComponent(Asset, TEXT("QuestObserver"));
			const auto* Other = GetComponent(Asset, TEXT("OtherObserver"));
			if (!HasSettings(First, A, Added) || !HasSettings(Other, B, Removed)
				|| First->GetObservedFacts().Num() != 1 || Other->GetObservedFacts().Num() != 1) return false;
			if (!bMixed) return true;
			const auto* QuestFirst = CastChecked<UQuestObserverComponent>(First);
			const auto* QuestOther = CastChecked<UQuestObserverComponent>(Other);
			const auto* FirstSettings = QuestFirst->GetObservedTags().Find(A);
			const auto* OtherSettings = QuestOther->GetObservedTags().Find(B);
			return QuestFirst->GetObservedTags().Num() == 1 && QuestOther->GetObservedTags().Num() == 1
				&& FirstSettings && FirstSettings->bObserveStarted && !FirstSettings->bObserveCompleted
				&& OtherSettings && !OtherSettings->bObserveStarted && OtherSettings->bObserveCompleted;
		};
		if (bDeferred)
		{
			if (!TestTrue(TEXT("The failed publication leaves each observer on its own tag"), KeysMatch(Blueprint, Old, New))) return false;
			auto* QuestObserver = CastChecked<UQuestObserverComponent>(GetComponent(Blueprint, TEXT("QuestObserver")));
			if (bRemoveSource)
			{
				{
					const FScopedTransaction Edit(INVTEXT("Remove the source from both observer subscriptions"));
					QuestObserver->SetFlags(RF_Transactional);
					QuestObserver->Modify();
					QuestObserver->RemoveObservedFact(Old);
					QuestObserver->RemoveObservedTag(Old);
				}
				if (!Platform.SetReadOnly(*TagConfig, bOriginalReadOnly)) return false;
				int32 Compiled = 0;
				if (!TestTrue(TEXT("Retry without resurrecting the deliberately removed subscriptions"),
					Module.CompileQuestlineAndNeighborhood(Fixture.Graph, Compiled) && Compiled > 0
					&& QuestObserver->GetObservedFacts().IsEmpty() && QuestObserver->GetObservedTags().IsEmpty())) return false;
				if (!TestTrue(TEXT("Two Undos restore the originally authored source and its settings"),
					GEditor->UndoTransaction() && GEditor->UndoTransaction() && KeysMatch(Blueprint, Old, New))) return false;
				if (!TestTrue(TEXT("Redo the graph rename independently of the separate edit"), GEditor->RedoTransaction())) return false;
				TestTrue(TEXT("Both subscription keys follow Redo of the graph rename while the removed subscriptions are restored"),
					KeysMatch(Blueprint, New, New));
				TestTrue(TEXT("Redo of the separate removal leaves the independent neighbor unchanged"), GEditor->RedoTransaction()
					&& QuestObserver->GetObservedFacts().IsEmpty() && QuestObserver->GetObservedTags().IsEmpty()
					&& HasSettings(GetComponent(Blueprint, TEXT("OtherObserver")), New, Removed));
				return !HasAnyErrors();
			}
			{
				const FScopedTransaction Edit(INVTEXT("Edit observer settings independently"));
				QuestObserver->SetFlags(RF_Transactional);
				QuestObserver->Modify();
				QuestObserver->AddObservedFact(Old, Removed);
				QuestObserver->AddObservedTag(Old, Completed);
			}
			if (!Platform.SetReadOnly(*TagConfig, bOriginalReadOnly)) return false;
			int32 Compiled = 0;
			if (!TestTrue(TEXT("An ordinary Compile retries the blocked publication"),
				Module.CompileQuestlineAndNeighborhood(Fixture.Graph, Compiled) && Compiled > 0)) return false;
			const auto SettingsMoved = [&]
			{
				const auto* Observer = CastChecked<UQuestObserverComponent>(GetComponent(Blueprint, TEXT("QuestObserver")));
				const auto* QuestSettings = Observer->GetObservedTags().Find(New);
				return Observer->GetObservedTags().Num() == 1 && Observer->GetObservedFacts().Num() == 1
					&& HasSettings(Observer, New, Removed) && QuestSettings && !QuestSettings->bObserveStarted
					&& QuestSettings->bObserveCompleted && HasSettings(GetComponent(Blueprint, TEXT("OtherObserver")), New, Removed);
			};
			if (!TestTrue(TEXT("Both deferred key moves retain the live settings and routing"), SettingsMoved())) return false;
			if (!TestTrue(TEXT("Undo the independent settings edit"), GEditor->UndoTransaction())) return false;
			TestTrue(TEXT("Undo of the rename restores the source keys and leaves the settings edit undone"),
				GEditor->UndoTransaction() && KeysMatch(Blueprint, Old, New));
			TestTrue(TEXT("Redo of the rename moves only the original subscription keys"),
				GEditor->RedoTransaction() && KeysMatch(Blueprint, New, New));
			TestTrue(TEXT("Redo of the settings edit restores the independently authored settings"),
				GEditor->RedoTransaction() && SettingsMoved());
			return !HasAnyErrors();
		}
		if (!TestTrue(TEXT("Apply preserves the independent settings and routing"), KeysMatch(Blueprint, New, New))) return false;
		FGameplayTag Last = New;
		if (bChain)
		{
			if (!Rename(INVTEXT("RenamedAgain"))) return false;
			Last = FSimpleQuestEditorUtilities::FindCompiledTagForNode(Step);
			if (!TestTrue(TEXT("The second command migrates both references to the new destination"), Last != New && KeysMatch(Blueprint, Last, Last))) return false;
		}
		if (bCold && !TestTrue(TEXT("Save the Blueprint while the published redirects are active"), SaveBlueprintAsset(*Blueprint))) return false;
		if (bChain && !TestTrue(TEXT("Undo of the second rename restores the intermediate names"),
			GEditor->UndoTransaction() && KeysMatch(Blueprint, New, New))) return false;
		if (!TestTrue(TEXT("Undo of the first rename restores only the original source"),
			GEditor->UndoTransaction() && KeysMatch(Blueprint, Old, New))) return false;
		if (bCold)
		{
			if (!TestTrue(TEXT("Undo marks the corrected saved Blueprint dirty"), Blueprint->GetPackage()->IsDirty() && SaveBlueprintAsset(*Blueprint))) return false;
			UPackage* Readback = CreatePackage(*(TEXT("/Temp/") + ID + TEXT("_ReadsUndo")));
			Readback->SetPackageFlags(PKG_ForDiffing);
			FLinkerInstancingContext Instancing;
			Instancing.AddPackageMapping(Blueprint->GetPackage()->GetFName(), Readback->GetFName());
			Readback = LoadPackage(Readback, *BlueprintPackage, LOAD_DisableCompileOnLoad, nullptr, &Instancing);
			const auto* Saved = Readback ? FindObjectFast<UBlueprint>(Readback, Blueprint->GetFName()) : nullptr;
			const bool bSaved = TestTrue(TEXT("A separate package read finds the source and the genuine destination"), KeysMatch(Saved, Old, New));
			if (Readback) ResetLoaders(Readback);
			if (!bSaved) return false;

			TStrongObjectPtr<UGameInstance> Instance(NewObject<UGameInstance>(GEngine));
			Instance->InitializeStandalone();
			UWorld* World = Instance->GetWorld();
			if (!TestNotNull(TEXT("Start a new world using the restored Blueprint"), World)) return false;
			ON_SCOPE_EXIT
			{
				Instance->Shutdown();
				GEngine->DestroyWorldContext(World);
				World->DestroyWorld(false);
			};
			AActor* Actor = World->SpawnActor<AActor>(Blueprint->GeneratedClass);
			if (!TestNotNull(TEXT("Spawn the real Blueprint with both authored components"), Actor)) return false;
			TStrongObjectPtr<UQuestEditingStartObserver> SourceDelivery(NewObject<UQuestEditingStartObserver>());
			TStrongObjectPtr<UQuestEditingStartObserver> DirectDelivery(NewObject<UQuestEditingStartObserver>());
			TInlineComponentArray<USimpleCoreObserverComponent*> Observers(Actor);
			if (!TestEqual(TEXT("Both independent observers are instantiated"), Observers.Num(), 2)) return false;
			for (USimpleCoreObserverComponent* Observer : Observers)
			{
				if (bGiver)
				{
					const auto* SpawnedGiver = Cast<UQuestGiverComponent>(Observer);
					const auto ExpectedOffers = Observer->GetObservedFacts().Contains(Old) ? OrderedOffers(Old) : TArray<FGameplayTag>{New};
					TestTrue(TEXT("Spawned giver offers match the restored source and its direct neighbor"),
						SpawnedGiver && SpawnedGiver->GetOfferOrder() == ExpectedOffers);
				}
				UQuestEditingStartObserver* Delivery = Observer->GetObservedFacts().Contains(Old) ? SourceDelivery.Get() : DirectDelivery.Get();
				Observer->OnFactAdded.AddDynamic(Delivery, &UQuestEditingStartObserver::OnFactAdded);
				Observer->OnFactRemoved.AddDynamic(Delivery, &UQuestEditingStartObserver::OnFactRemoved);
				Observer->RegisterFactObserver();
			}
			UWorldStateSubsystem* State = Instance->GetSubsystem<UWorldStateSubsystem>();
			State->AddFact(Old);
			State->RemoveFact(Old);
			State->AddFact(New);
			State->RemoveFact(New);
			if (!TestTrue(TEXT("The new world delivers each fact to its restored owner with the authored filters"),
				SourceDelivery->AddedFacts == TArray<FGameplayTag>{Old} && SourceDelivery->RemovedFacts.IsEmpty()
				&& DirectDelivery->RemovedFacts == TArray<FGameplayTag>{New} && DirectDelivery->AddedFacts.IsEmpty())) return false;
		}
		return TestTrue(TEXT("Redo reapplies only the first migrated key"), GEditor->RedoTransaction() && KeysMatch(Blueprint, New, New))
			&& (!bChain || TestTrue(TEXT("Redo of the second rename remigrates both intermediate keys"),
				GEditor->RedoTransaction() && KeysMatch(Blueprint, Last, Last))) && !HasAnyErrors();
	}
	Step->NodeLabel = INVTEXT("Renamed");
	AddExpectedMessagePlain(bCheckFacts ? TEXT("Cannot publish this rename: ObservedFacts") : TEXT("Cannot publish this rename: ObservedTags"),
		EAutomationExpectedMessageFlags::Contains, 1);
	if (!TestTrue(TEXT("Compilation refuses the conflicting tag migration before publication"), !Compiler.Compile(Fixture.Graph)
		&& Fixture.Graph->GetCompiledNodes().Contains(Old.GetTagName()) && Compiler.GetDetectedRenames().IsEmpty())) return false;
	if (!Component)
	{
		Blueprint = Cast<UBlueprint>(BlueprintPath.TryLoad());
		if (Blueprint && Blueprint->SimpleConstructionScript)
		{
			Node = Blueprint->SimpleConstructionScript->FindSCSNode(TEXT("QuestObserver"));
			if (Node) Component = Cast<USimpleCoreObserverComponent>(Node->ComponentTemplate);
		}
	}
	if (!Component) return false;
	if (bCheckFacts)
	{
		if (bMixed)
		{
			AddExpectedMessagePlain(TEXT("Cannot rename ObservedFacts"), EAutomationExpectedMessageFlags::Contains, 1);
			if (!TestEqual(TEXT("The direct rename rejects a collision before modifying either map"),
				Component->ApplyTagRenames({{Old.GetTagName(), New.GetTagName()}}), 0)) return false;
			const auto* QuestObserver = CastChecked<UQuestObserverComponent>(Component);
			if (!TestTrue(TEXT("The other map remains untouched"), QuestObserver->GetObservedTags().Num() == 1
				&& QuestObserver->GetObservedTags().Contains(Old))) return false;
		}
		return TestTrue(TEXT("Both fact subscriptions keep their flags and routing"), Component->GetObservedFacts().Num() == 2
			&& HasSettings(Component, Old, Added) && HasSettings(Component, New, Removed));
	}
	const auto* QuestObserver = CastChecked<UQuestObserverComponent>(Component);
	const FObservedQuestEventSettings* A = QuestObserver->GetObservedTags().Find(Old);
	const FObservedQuestEventSettings* B = QuestObserver->GetObservedTags().Find(New);
	return TestTrue(TEXT("Both authored subscriptions still have their original flags"), A && B
		&& A->bObserveStarted && !A->bObserveCompleted && !B->bObserveStarted && B->bObserveCompleted);
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestObserverRenamePreservesSubscriptions_IndependentColdFactObservers, FQuestObserverRenamePreservesSubscriptions, "SimpleQuest.Resolver.Apply.ObserverRenamePreservesSubscriptions.IndependentColdFactObservers", TestFlags)
bool FQuestObserverRenamePreservesSubscriptions_IndependentColdFactObservers::RunTest(const FString&)
{
	return RunVariant(TEXT("IndependentColdFactObservers"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestObserverRenamePreservesSubscriptions_IndependentColdMixedChain, FQuestObserverRenamePreservesSubscriptions, "SimpleQuest.Resolver.Apply.ObserverRenamePreservesSubscriptions.IndependentColdMixedChain", TestFlags)
bool FQuestObserverRenamePreservesSubscriptions_IndependentColdMixedChain::RunTest(const FString&)
{
	return RunVariant(TEXT("IndependentColdMixedChain"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestObserverRenamePreservesSubscriptions_IndependentColdMixedObservers, FQuestObserverRenamePreservesSubscriptions, "SimpleQuest.Resolver.Apply.ObserverRenamePreservesSubscriptions.IndependentColdMixedObservers", TestFlags)
bool FQuestObserverRenamePreservesSubscriptions_IndependentColdMixedObservers::RunTest(const FString&)
{
	return RunVariant(TEXT("IndependentColdMixedObservers"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestObserverRenamePreservesSubscriptions_IndependentColdSCSGiverFirst, FQuestObserverRenamePreservesSubscriptions, "SimpleQuest.Resolver.Apply.ObserverRenamePreservesSubscriptions.IndependentColdSCSGiverFirst", TestFlags)
bool FQuestObserverRenamePreservesSubscriptions_IndependentColdSCSGiverFirst::RunTest(const FString&)
{
	return RunVariant(TEXT("IndependentColdSCSGiverFirst"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestObserverRenamePreservesSubscriptions_IndependentColdSCSGiverLast, FQuestObserverRenamePreservesSubscriptions, "SimpleQuest.Resolver.Apply.ObserverRenamePreservesSubscriptions.IndependentColdSCSGiverLast", TestFlags)
bool FQuestObserverRenamePreservesSubscriptions_IndependentColdSCSGiverLast::RunTest(const FString&)
{
	return RunVariant(TEXT("IndependentColdSCSGiverLast"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestObserverRenamePreservesSubscriptions_IndependentDeferredMixed, FQuestObserverRenamePreservesSubscriptions, "SimpleQuest.Resolver.Apply.ObserverRenamePreservesSubscriptions.IndependentDeferredMixed", TestFlags)
bool FQuestObserverRenamePreservesSubscriptions_IndependentDeferredMixed::RunTest(const FString&)
{
	return RunVariant(TEXT("IndependentDeferredMixed"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestObserverRenamePreservesSubscriptions_IndependentDeferredMixedRemovedSource, FQuestObserverRenamePreservesSubscriptions, "SimpleQuest.Resolver.Apply.ObserverRenamePreservesSubscriptions.IndependentDeferredMixedRemovedSource", TestFlags)
bool FQuestObserverRenamePreservesSubscriptions_IndependentDeferredMixedRemovedSource::RunTest(const FString&)
{
	return RunVariant(TEXT("IndependentDeferredMixedRemovedSource"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestObserverRenamePreservesSubscriptions_IndependentObserversUndoRedo, FQuestObserverRenamePreservesSubscriptions, "SimpleQuest.Resolver.Apply.ObserverRenamePreservesSubscriptions.IndependentObserversUndoRedo", TestFlags)
bool FQuestObserverRenamePreservesSubscriptions_IndependentObserversUndoRedo::RunTest(const FString&)
{
	return RunVariant(TEXT("IndependentObserversUndoRedo"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestObserverRenamePreservesSubscriptions_IndependentSCSGiverFirst, FQuestObserverRenamePreservesSubscriptions, "SimpleQuest.Resolver.Apply.ObserverRenamePreservesSubscriptions.IndependentSCSGiverFirst", TestFlags)
bool FQuestObserverRenamePreservesSubscriptions_IndependentSCSGiverFirst::RunTest(const FString&)
{
	return RunVariant(TEXT("IndependentSCSGiverFirst"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestObserverRenamePreservesSubscriptions_IndependentSCSGiverLast, FQuestObserverRenamePreservesSubscriptions, "SimpleQuest.Resolver.Apply.ObserverRenamePreservesSubscriptions.IndependentSCSGiverLast", TestFlags)
bool FQuestObserverRenamePreservesSubscriptions_IndependentSCSGiverLast::RunTest(const FString&)
{
	return RunVariant(TEXT("IndependentSCSGiverLast"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestObserverRenamePreservesSubscriptions_LoadedBlueprint, FQuestObserverRenamePreservesSubscriptions, "SimpleQuest.Resolver.Apply.ObserverRenamePreservesSubscriptions.LoadedBlueprint", TestFlags)
bool FQuestObserverRenamePreservesSubscriptions_LoadedBlueprint::RunTest(const FString&)
{
	return RunVariant(TEXT("LoadedBlueprint"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestObserverRenamePreservesSubscriptions_LoadedFactObserver, FQuestObserverRenamePreservesSubscriptions, "SimpleQuest.Resolver.Apply.ObserverRenamePreservesSubscriptions.LoadedFactObserver", TestFlags)
bool FQuestObserverRenamePreservesSubscriptions_LoadedFactObserver::RunTest(const FString&)
{
	return RunVariant(TEXT("LoadedFactObserver"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestObserverRenamePreservesSubscriptions_MixedObserver, FQuestObserverRenamePreservesSubscriptions, "SimpleQuest.Resolver.Apply.ObserverRenamePreservesSubscriptions.MixedObserver", TestFlags)
bool FQuestObserverRenamePreservesSubscriptions_MixedObserver::RunTest(const FString&)
{
	return RunVariant(TEXT("MixedObserver"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestObserverRenamePreservesSubscriptions_UnloadedBlueprint, FQuestObserverRenamePreservesSubscriptions, "SimpleQuest.Resolver.Apply.ObserverRenamePreservesSubscriptions.UnloadedBlueprint", TestFlags)
bool FQuestObserverRenamePreservesSubscriptions_UnloadedBlueprint::RunTest(const FString&)
{
	return RunVariant(TEXT("UnloadedBlueprint"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestObserverRenamePreservesSubscriptions_UnloadedFactObserver, FQuestObserverRenamePreservesSubscriptions, "SimpleQuest.Resolver.Apply.ObserverRenamePreservesSubscriptions.UnloadedFactObserver", TestFlags)
bool FQuestObserverRenamePreservesSubscriptions_UnloadedFactObserver::RunTest(const FString&)
{
	return RunVariant(TEXT("UnloadedFactObserver"));
}

namespace QuestRenameUndo
{
// Prepare from the authored graph, then apply only the reviewed data. Tests may change disk
// availability between these calls without changing the edit itself.
struct FReviewedRename
{
	UQuestlineGraph& Graph;
	FString Format;
	TMap<FString, FString> Files;
	FQuestInPlacePlan Plan;
	FString Error;

	FReviewedRename(UQuestlineGraph& InGraph, const FString& InFormat) : Graph(InGraph), Format(InFormat) {}

	bool Prepare(UQuestlineNode_Step& Step, const FText& Label, UQuestlineNode_Step* Other = nullptr)
	{
		auto& Module = ISimpleQuestEditorModule::Get();
		TArray<FString> Warnings;
		const FString OtherFormat = Format == TEXT("JSON") ? TEXT("TSV") : TEXT("JSON");
		TMap<FString, FString> Alternate;
		{
			const TGuardValue<FText> Proposed(Step.NodeLabel, Label);
			const FText Original = Other ? Other->NodeLabel : FText::GetEmpty();
			if (Other) Other->NodeLabel = INVTEXT("SecondRenamed");
			ON_SCOPE_EXIT { if (Other) Other->NodeLabel = Original; };
			if (!Module.ExportQuestline(&Graph, Format, nullptr, Files, Warnings, Error)
				|| !Module.ExportQuestline(&Graph, OtherFormat, nullptr, Alternate, Warnings, Error)) return false;
		}
		// Exercise both real parsers on the same nodes. Compare the public semantic preview,
		// not the fingerprint of the two intentionally different source files.
		FQuestPlanRunItem A, B;
		A.bPlanned = B.bPlanned = true;
		if (!Module.PlanInPlaceImport(Files, Format, &Graph, nullptr, false, A.Plan, Error)
			|| !Module.PlanInPlaceImport(Alternate, OtherFormat, &Graph, nullptr, false, B.Plan, Error)) return false;
		if (BuildQuestPlanRunJson({A}, {}, {}) != BuildQuestPlanRunJson({B}, {}, {}))
		{
			Error = TEXT("JSON and TSV produced different rename plans for the same graph.");
			return false;
		}
		Plan = MoveTemp(A.Plan);
		return true;
	}

	bool Apply()
	{
		const FScopedTransaction Transaction(INVTEXT("Apply the reviewed quest rename"));
		FQuestInPlacePlan Applied;
		return ISimpleQuestEditorModule::Get().ApplyInPlaceImport(Files, Format, &Graph, nullptr, false, false, Plan, Applied, Error);
	}
};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRedirectTerminal, "SimpleQuest.Resolver.Apply.RedirectTerminal", TestFlags)
bool FQuestRedirectTerminal::RunTest(const FString&)
{
	const FString Directory = QuestPublication::ConfigDir();
	const FString Ini = Directory / TEXT("DefaultGameplayTags.ini");
	const FString Chain = TEXT("[/Script/GameplayTags.GameplayTagsSettings]\n")
		TEXT("+GameplayTagRedirects=(OldTagName=\"Quest.A\",NewTagName=\"Quest.B\")\n")
		TEXT("+GameplayTagRedirects=(OldTagName=\"Quest.B\",NewTagName=\"Quest.C\")\n");
	if (!FFileHelper::SaveStringToFile(Chain, *Ini)) return false;
	int32 Added = 0;
	const FName A(TEXT("Quest.A")), B(TEXT("Quest.B")), C(TEXT("Quest.C"));
	AddExpectedMessagePlain(TEXT("already redirects to"), EAutomationExpectedMessageFlags::Contains, 1);
	TestFalse(TEXT("An intermediate hop does not confirm the requested endpoint"),
		FSimpleQuestEditorUtilities::TryWriteGameplayTagRedirects({{A,B}}, Added));
	TestTrue(TEXT("The terminal endpoint is idempotent"),
		FSimpleQuestEditorUtilities::TryWriteGameplayTagRedirects({{A,C}}, Added) && !Added);
	FString Result;
	return TestTrue(TEXT("Neither attempt changes the existing redirects"), FFileHelper::LoadFileToString(Result, *Ini) && Result == Chain);
}

namespace QuestRenameUndo
{
enum class EConsumer { Late, Resident, Manual };
enum class ETransaction { Group, Chain, Separate };
enum class EBlocked { None, First, Second, Both };
struct FGroup
{
	const TCHAR* Name;
	EConsumer Consumer;
	ETransaction Transaction = ETransaction::Group;
	EBlocked Block = EBlocked::None;
	const TCHAR* Format = TEXT("TSV");
};
constexpr FGroup Groups[] =
{
	{TEXT("LateJSON"), EConsumer::Late, ETransaction::Group, EBlocked::None, TEXT("JSON")},
	{TEXT("ChainTSV"), EConsumer::Late, ETransaction::Chain},
	{TEXT("ResidentTSV"), EConsumer::Resident},
	{TEXT("ManualTSV"), EConsumer::Manual},
	{TEXT("SeparateTSV"), EConsumer::Late, ETransaction::Separate},
#if PLATFORM_WINDOWS
	{TEXT("RetryChainTSV"), EConsumer::Resident, ETransaction::Chain, EBlocked::First},
	{TEXT("RetryTwoTSV"), EConsumer::Resident, ETransaction::Group, EBlocked::First},
	{TEXT("DeferredTSV"), EConsumer::Resident, ETransaction::Group, EBlocked::Second},
	{TEXT("TwoPendingTSV"), EConsumer::Resident, ETransaction::Separate, EBlocked::Both},
#endif
};
}

class FQuestResolver_GroupedTagRenameUndo : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestResolver_GroupedTagRenameUndo::RunVariant(const FString& Scenario)
{
	using namespace QuestRenameUndo;
	const auto* Case = MakeArrayView(Groups).FindByPredicate( [&](const FGroup& G) { return Scenario == G.Name; });
	if (!Case) return false;
	const bool bChain = Case->Transaction == ETransaction::Chain;
	const bool bPair = Case->Block == EBlocked::Both;
	const bool bRetryFirst = bPair || Case->Block == EBlocked::First;
	const bool bRetrySecond = bPair || Case->Block == EBlocked::Second;
	const bool bRetry = bRetryFirst || bRetrySecond;
	const bool bManual = Case->Consumer == EConsumer::Manual;
	const bool bResident = Case->Consumer != EConsumer::Late;
	const bool bSeparate = Case->Transaction == ETransaction::Separate;
	const FString Format = Case->Format;
	const FString ID = TEXT("GroupedUndo_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	QuestTestFixtures::FCompileFixture First(*(TEXT("/Temp/") + ID + TEXT("_First")));
	QuestTestFixtures::FCompileFixture Other(*(TEXT("/Temp/") + ID + TEXT("_Other")));
	First.Graph->SetQuestlineID(ID + TEXT("_First"));
	Other.Graph->SetQuestlineID(ID + TEXT("_Other"));
	UQuestlineGraph& Second = bChain ? *First.Graph : *Other.Graph;
	const auto Prepare = [](UQuestlineGraph& Graph)
	{
		TArray<UQuestlineNode_Step*> Steps;
		Graph.QuestlineEdGraph->GetNodesOfClass(Steps);
		if (Steps.IsEmpty()) return static_cast<UQuestlineNode_Step*>(nullptr);
		Steps[0]->QuestGuid = FGuid::NewGuid();
		FQuestlineGraphCompiler Compiler;
		return Compiler.Compile(&Graph) ? Steps[0] : nullptr;
	};
	auto* StepA = Prepare(*First.Graph);
	auto* StepB = bChain ? StepA : Prepare(Second);
	if (!StepA || !StepB) return false;
	const FGameplayTag A1 = FSimpleQuestEditorUtilities::FindCompiledTagForNode(StepA);
	const FGameplayTag A2 = FSimpleQuestEditorUtilities::FindCompiledTagForNode(StepB);
	const auto MakeName = [](FGameplayTag Tag, const TCHAR* Label)
	{
		const FString Name = Tag.ToString();
		int32 Dot = 0;
		Name.FindLastChar(TEXT('.'), Dot);
		return Name.Left(Dot + 1) + Label;
	};
	FGameplayTag B1;
	FGameplayTag FinalSecond;
	const TCHAR* SecondLabel = bChain ? TEXT("ThirdName") : TEXT("SecondName");
	const FScopedFixtureGameplayTags DestinationTags(TEXT("SimpleQuest"), TEXT("SimpleQuest"),
		{{B1, *MakeName(A1, TEXT("FirstName"))}, {FinalSecond, *MakeName(A2, SecondLabel)}});
	ON_SCOPE_EXIT { FSimpleQuestEditorUtilities::RemoveGameplayTagRedirects({A1.GetTagName(), A2.GetTagName(), B1.GetTagName()}); };

	// Mount the fixture in Saved/Diff, away from the project's authored content.
	const FString Mount = TEXT("/Game/SimpleQuestAutomation/") + ID + TEXT("/");
	const FString Filesystem = FPaths::ConvertRelativePathToFull(FPaths::DiffDir() / ID) + TEXT("/");
	FPackageName::RegisterMountPoint(Mount, Filesystem);
	ON_SCOPE_EXIT { FPackageName::UnRegisterMountPoint(Mount, Filesystem); };
	const FString TableName = Mount + TEXT("DT_Reference");
	const FString Filename = FPackageName::LongPackageNameToFilename(TableName, FPackageName::GetAssetPackageExtension());
	if (!TestTrue(TEXT("The fixture writes only under Saved/Diff"), FPaths::IsUnderDirectory(
		FPaths::ConvertRelativePathToFull(Filename), Filesystem))) return false;
	const FSoftObjectPath TablePath(TableName + TEXT(".DT_Reference"));
	const FName FirstRow(TEXT("First"));
	const FName SecondRow(TEXT("Second"));
	const FName DirectRow(TEXT("DirectDestination"));
	const auto WriteRow = [](UDataTable& Table, FName Key, FGameplayTag Tag)
	{
		FQuestTagRenameTestRow Row;
		Row.outcome = Tag;
		Table.AddRow(Key, Row);
	};
	const auto ReadRow = [](const UDataTable& Table, FName Key)
	{
		const auto* Row = Table.FindRow<FQuestTagRenameTestRow>(Key, TEXT("Grouped quest rename"));
		return Row ? Row->outcome : FGameplayTag();
	};
	const auto SaveTable = [&](UDataTable& Table)
	{
		FSavePackageArgs Args;
		Args.TopLevelFlags = RF_Public | RF_Standalone;
		return UPackage::SavePackage(Table.GetPackage(), &Table, *Filename, Args);
	};
	UPackage* Package = CreatePackage(*TableName);
	auto* Table = NewObject<UDataTable>(Package, TEXT("DT_Reference"), RF_Public | RF_Standalone);
	Table->RowStruct = FQuestTagRenameTestRow::StaticStruct();
	WriteRow(*Table, FirstRow, A1);
	if (!bChain) WriteRow(*Table, SecondRow, A2);
	WriteRow(*Table, DirectRow, B1);
	const FName OrderedRow(TEXT("Ordered"));
	if (bPair)
	{
		FQuestTagRenameTestRow Ordered;
		Ordered.ReferencedTags.AddTag(A2);
		Ordered.ReferencedTags.AddTag(A1);
		Table->AddRow(OrderedRow, Ordered);
	}
	FAssetRegistryModule::AssetCreated(Table);
	ON_SCOPE_EXIT
	{
		if (UPackage* Loaded = FindPackage(nullptr, *TableName))
		{
			Loaded->SetDirtyFlag(false);
			ResetLoaders(Loaded);
			FAssetRegistryModule::PackageDeleted(Loaded);
		}
	};
	IFileManager::Get().MakeDirectory(*Filesystem, true);
	if (!TestTrue(TEXT("Save the external tagged consumer"), SaveTable(*Table))) return false;
	FAssetRegistryModule::GetRegistry().ScanFilesSynchronous({Filename}, true);
	if (!bResident)
	{
		Package->SetDirtyFlag(false);
		const TArray<UPackage*> Packages{Package};
		UPackageTools::FUnloadPackageParams Unload(Packages);
		Unload.bResetTransBuffer = false;
		if (!TestTrue(TEXT("The external consumer is cold before the first Apply"), UPackageTools::UnloadPackages(Unload)
			&& TablePath.ResolveObject() == nullptr)) return false;
		Table = nullptr;
	}
	if (bManual)
	{
		const FScopedTransaction Edit(INVTEXT("Set the reference manually before the two Applies"));
		Table->SetFlags(RF_Transactional);
		Table->Modify();
		WriteRow(*Table, FirstRow, B1);
	}

	auto& Module = ISimpleQuestEditorModule::Get();
	const auto Rename = [&](UQuestlineGraph& Graph, UQuestlineNode_Step& Step, const TCHAR* Label)
	{
		QuestRenameUndo::FReviewedRename Edit(Graph, Format);
		if (Edit.Prepare(Step, FText::FromString(Label)) && Edit.Apply()) return true;
		AddError(Edit.Error);
		return false;
	};

	TOptional<FScopedTransaction> Group;
	if (!bSeparate) Group.Emplace(INVTEXT("Apply two quest data changes"));
	const FString TagConfig = QuestPublication::ConfigDir() / TEXT("DefaultGameplayTags.ini");
	auto& Platform = FPlatformFileManager::Get().GetPlatformFile();
	const bool bWasReadOnly = Platform.IsReadOnly(*TagConfig);
	ON_SCOPE_EXIT { if (bRetry) Platform.SetReadOnly(*TagConfig, bWasReadOnly); };
	const auto LockPublication = [&]
	{
		AddExpectedMessagePlain(TEXT("WriteGameplayTagRedirects: failed to write"), EAutomationExpectedMessageFlags::Contains, bPair ? 0 : 1);
		return TestTrue(TEXT("A publication cannot write its INI file"), Platform.SetReadOnly(*TagConfig, true));
	};
	if (bRetryFirst && !LockPublication()) return false;
	if (!Rename(*First.Graph, *StepA, TEXT("FirstName"))) return false;
	if (bRetryFirst && !bPair && !TestTrue(TEXT("The second Apply can retry the first publication"), Platform.SetReadOnly(*TagConfig, bWasReadOnly))) return false;
	if (!bResident)
	{
		if (!TestNull(TEXT("The first Apply leaves the saved table cold"), TablePath.ResolveObject())) return false;
		Table = Cast<UDataTable>(TablePath.TryLoad());
	}
	const FGameplayTag Between = bRetryFirst ? A1 : B1;
	if (!TestTrue(TEXT("The table reflects the current publication before the second Apply"),
		Table && ReadRow(*Table, FirstRow) == Between && (bChain || ReadRow(*Table, SecondRow) == A2))) return false;
	if (bRetrySecond && !bPair && !LockPublication()) return false;
	if (!Rename(Second, *StepB, SecondLabel)) return false;
	Group.Reset();
	if (bRetrySecond)
	{
		if (!TestEqual(TEXT("The second change has no effect on the table until publication"), ReadRow(*Table, SecondRow), A2)
			|| !TestTrue(TEXT("A later compile can retry publication"), Platform.SetReadOnly(*TagConfig, bWasReadOnly))) return false;
		QuestTestFixtures::FCompileFixture Peer(*(TEXT("/Temp/") + ID + TEXT("_Peer")));
		Peer.Graph->SetQuestlineID(ID + TEXT("_Peer"));
		int32 Count = 0;
		if (!TestTrue(TEXT("An independent public compile retries after the original transaction closes"),
			Module.CompileQuestlineAndNeighborhood(Peer.Graph, Count) && Count > 0)) return false;
	}
	const auto HasExport = [](const UQuestlineGraph& Graph, FGameplayTag Tag, const UQuestlineNode_Step& Step)
	{
		const auto* Node = Graph.GetCompiledNodes().FindRef(Tag.GetTagName()).Get();
		return Node && Node->GetOuter() == &Graph && Node->GetAuthoredNodeGuid() == Step.QuestGuid;
	};
	const auto Verify = [&](FGameplayTag ExpectedGraphA, FGameplayTag ExpectedGraphB, FGameplayTag ExpectedFirst,
		FGameplayTag ExpectedSecond, FGameplayTag ExpectedDirect)
	{
		FGameplayTag PublishedA, PublishedB;
		auto& Tags = UGameplayTagsManager::Get();
		if (bPair)
		{
			const auto* Row = Table->FindRow<FQuestTagRenameTestRow>(OrderedRow, TEXT("Ordered pair"));
			TestTrue(TEXT("The second change keeps the position next to the first renamed element"),
				Row && Row->ReferencedTags.GetGameplayTagArray() == TArray<FGameplayTag>{ExpectedSecond, ExpectedFirst});
		}
		return Tags.ImportSingleGameplayTag(PublishedA, A1.GetTagName()) && PublishedA == ExpectedGraphA
			&& Tags.ImportSingleGameplayTag(PublishedB, A2.GetTagName()) && PublishedB == ExpectedGraphB
			&& HasExport(*First.Graph, ExpectedGraphA, *StepA) && HasExport(Second, ExpectedGraphB, *StepB)
			&& ReadRow(*Table, FirstRow) == ExpectedFirst && (bChain || ReadRow(*Table, SecondRow) == ExpectedSecond)
			&& ReadRow(*Table, DirectRow) == ExpectedDirect;
	};
	const auto VerifyApplied = [&]
	{
		return Verify(bChain ? FinalSecond : B1, FinalSecond, bChain ? FinalSecond : B1, FinalSecond, bChain ? FinalSecond : B1);
	};
	if (!TestTrue(TEXT("Both publications and their in-memory references are current"), VerifyApplied())) return false;
	if (bSeparate && !TestTrue(TEXT("The first Undo of separate Applies leaves the first publication current"),
		GEditor->UndoTransaction() && Verify(B1, A2, B1, A2, B1))) return false;
	const FGameplayTag ExpectedOriginal = bManual ? B1 : A1;
	if (!TestTrue(TEXT("One Undo restores both graphs, their publications and the table for the grouped changes"),
		GEditor->UndoTransaction() && Verify(A1, A2, ExpectedOriginal, A2, B1))) return false;
	if (!TestTrue(TEXT("Save the restored consumer"), SaveTable(*Table))) return false;
	const auto* Reread = QuestTestFixtures::ReadBack(*Table);
	TestTrue(TEXT("A separate package load sees the restored source and the genuine destination"),
		Reread && ReadRow(*Reread, FirstRow) == ExpectedOriginal && (bChain || ReadRow(*Reread, SecondRow) == A2)
		&& ReadRow(*Reread, DirectRow) == B1);

	if (bSeparate && !TestTrue(TEXT("A separate Redo reapplies just the first publication"),
		GEditor->RedoTransaction() && Verify(B1, A2, B1, A2, B1))) return false;
	return TestTrue(TEXT("One Redo reapplies both members of the grouped command"), GEditor->RedoTransaction() && VerifyApplied())
		&& !HasAnyErrors();
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_GroupedTagRenameUndo_ChainTSV, FQuestResolver_GroupedTagRenameUndo, "SimpleQuest.Resolver.Apply.GroupedTagRenameUndo.ChainTSV", TestFlags)
bool FQuestResolver_GroupedTagRenameUndo_ChainTSV::RunTest(const FString&)
{
	return RunVariant(TEXT("ChainTSV"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_GroupedTagRenameUndo_DeferredTSV, FQuestResolver_GroupedTagRenameUndo, "SimpleQuest.Resolver.Apply.GroupedTagRenameUndo.DeferredTSV", TestFlags)
bool FQuestResolver_GroupedTagRenameUndo_DeferredTSV::RunTest(const FString&)
{
	return RunVariant(TEXT("DeferredTSV"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_GroupedTagRenameUndo_LateJSON, FQuestResolver_GroupedTagRenameUndo, "SimpleQuest.Resolver.Apply.GroupedTagRenameUndo.LateJSON", TestFlags)
bool FQuestResolver_GroupedTagRenameUndo_LateJSON::RunTest(const FString&)
{
	return RunVariant(TEXT("LateJSON"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_GroupedTagRenameUndo_ManualTSV, FQuestResolver_GroupedTagRenameUndo, "SimpleQuest.Resolver.Apply.GroupedTagRenameUndo.ManualTSV", TestFlags)
bool FQuestResolver_GroupedTagRenameUndo_ManualTSV::RunTest(const FString&)
{
	return RunVariant(TEXT("ManualTSV"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_GroupedTagRenameUndo_ResidentTSV, FQuestResolver_GroupedTagRenameUndo, "SimpleQuest.Resolver.Apply.GroupedTagRenameUndo.ResidentTSV", TestFlags)
bool FQuestResolver_GroupedTagRenameUndo_ResidentTSV::RunTest(const FString&)
{
	return RunVariant(TEXT("ResidentTSV"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_GroupedTagRenameUndo_RetryChainTSV, FQuestResolver_GroupedTagRenameUndo, "SimpleQuest.Resolver.Apply.GroupedTagRenameUndo.RetryChainTSV", TestFlags)
bool FQuestResolver_GroupedTagRenameUndo_RetryChainTSV::RunTest(const FString&)
{
	return RunVariant(TEXT("RetryChainTSV"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_GroupedTagRenameUndo_RetryTwoTSV, FQuestResolver_GroupedTagRenameUndo, "SimpleQuest.Resolver.Apply.GroupedTagRenameUndo.RetryTwoTSV", TestFlags)
bool FQuestResolver_GroupedTagRenameUndo_RetryTwoTSV::RunTest(const FString&)
{
	return RunVariant(TEXT("RetryTwoTSV"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_GroupedTagRenameUndo_SeparateTSV, FQuestResolver_GroupedTagRenameUndo, "SimpleQuest.Resolver.Apply.GroupedTagRenameUndo.SeparateTSV", TestFlags)
bool FQuestResolver_GroupedTagRenameUndo_SeparateTSV::RunTest(const FString&)
{
	return RunVariant(TEXT("SeparateTSV"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_GroupedTagRenameUndo_TwoPendingTSV, FQuestResolver_GroupedTagRenameUndo, "SimpleQuest.Resolver.Apply.GroupedTagRenameUndo.TwoPendingTSV", TestFlags)
bool FQuestResolver_GroupedTagRenameUndo_TwoPendingTSV::RunTest(const FString&)
{
	return RunVariant(TEXT("TwoPendingTSV"));
}

namespace QuestRenameUndo
{
// The label is only a stable automation ID. Describe the operation, its consumer and the
// independent edit separately so changing one does not select a different recovery algorithm.
enum class EIni : uint8 { Ready, Busy, Partial, PendingUndo, ReadOnlyUndo, DenyUndo, DenyRedo, DenyBoth };
enum class EOpen : uint8 { Resident, Late, BetweenRenames, AfterChain, BeforeRetry, WhileUndone };
enum class EEdit : uint8 { None, RenameAgain, Manual, ManualOnly, Direct, Ordered, NewDestination, UndoFirst, Amount, Container, RowName };
enum class ESave : uint8 { No, Yes };

struct FExample
{
	const TCHAR* Name;
	EIni Ini = EIni::Ready;
	EOpen Open = EOpen::Resident;
	EEdit Edit = EEdit::None;
	ESave Save = ESave::No;
	const TCHAR* Format = TEXT("TSV");
};

// Exercise both parsers on the same ordered data. The transaction is format-independent after import.
constexpr FExample Cases[] =
{
	{TEXT("Immediate")},
	{TEXT("LateLoadedPackage"), EIni::Ready, EOpen::Late},
	{TEXT("LateLoadedThenSaved"), EIni::Ready, EOpen::Late, EEdit::None, ESave::Yes},
	{TEXT("LateOpenedBetweenRenamesThenSaved"), EIni::Ready, EOpen::BetweenRenames, EEdit::RenameAgain, ESave::Yes},
	{TEXT("ManualEditBeforeRenameThenSaved"), EIni::Ready, EOpen::Late, EEdit::Manual, ESave::Yes},
	{TEXT("UntouchedManualEdit"), EIni::Ready, EOpen::Late, EEdit::ManualOnly},
	{TEXT("UntouchedManualEditThenSaved"), EIni::Ready, EOpen::Late, EEdit::ManualOnly, ESave::Yes},
#if PLATFORM_WINDOWS
	{TEXT("RetryExplicitOrderPartialIniJSON"), EIni::Partial, EOpen::Resident, EEdit::Ordered, ESave::No, TEXT("JSON")},
	{TEXT("RetryExplicitOrderFreshDestinationTSV"), EIni::Busy, EOpen::Resident, EEdit::NewDestination},
	{TEXT("LateSourceWhileUndone"), EIni::Busy, EOpen::WhileUndone, EEdit::NewDestination},
	{TEXT("OpenWhileUndone"), EIni::Busy, EOpen::WhileUndone, EEdit::Direct},
	{TEXT("RetryDirectOwnerOpenBetweenJSON"), EIni::Busy, EOpen::BeforeRetry, EEdit::Direct, ESave::No, TEXT("JSON")},
	{TEXT("RetryDirectOwnerOpenBetweenSavedBeforeRetryTSV"), EIni::Busy, EOpen::BeforeRetry, EEdit::Direct, ESave::Yes},
	{TEXT("RetryDirectOwnerBehindUndoJSON"), EIni::PendingUndo, EOpen::Resident, EEdit::Direct, ESave::No, TEXT("JSON")},
	{TEXT("RetryDirectOwnerTSV"), EIni::Busy, EOpen::Resident, EEdit::Direct},
	{TEXT("RetryExplicitOrderJSON"), EIni::Busy, EOpen::Resident, EEdit::Ordered, ESave::No, TEXT("JSON")},
	{TEXT("RetryThenUndo"), EIni::Busy},
	{TEXT("UndoThenRetry"), EIni::Busy, EOpen::Resident, EEdit::UndoFirst},
	{TEXT("ReadOnlyDuringUndo"), EIni::ReadOnlyUndo},
	{TEXT("SavedIntermediateUndoAfterRestart"), EIni::ReadOnlyUndo, EOpen::Resident, EEdit::None, ESave::Yes},
	{TEXT("SavedUndoAfterRestart"), EIni::ReadOnlyUndo, EOpen::Resident, EEdit::None, ESave::Yes},
	{TEXT("RetryBeforeNextRename"), EIni::Busy, EOpen::Resident, EEdit::RenameAgain},
	{TEXT("LateLoadedThroughRenameChain"), EIni::Busy, EOpen::AfterChain, EEdit::RenameAgain},
	{TEXT("LateOpenedAfterRetryThenSaved"), EIni::Busy, EOpen::BetweenRenames, EEdit::RenameAgain, ESave::Yes},
	{TEXT("ReadDeniedDuringUndo"), EIni::DenyUndo},
	{TEXT("ReadDeniedDuringRedo"), EIni::DenyRedo},
	{TEXT("UndoRedoWhileReadDenied"), EIni::DenyBoth},
	{TEXT("RetryPreservesUndoneAmountJSON"), EIni::Busy, EOpen::Resident, EEdit::Amount, ESave::No, TEXT("JSON")},
	{TEXT("RetryPreservesContainerAfterIndependentEdit"), EIni::Busy, EOpen::Resident, EEdit::Container},
	{TEXT("RetryWithIndependentRowRename"), EIni::Busy, EOpen::Resident, EEdit::RowName},
#endif
};
}

static bool ReadRestartFixture(FAutomationTestBase& Check, const FString& SaveRoot, const FString& LocalRoot, const FString& ArchiveDir, bool bIntermediate)
{
	const FString File = LocalRoot / TEXT("QL_CompileFixture.uasset");
	const FSoftObjectPath Path(SaveRoot + TEXT("QL_CompileFixture.QL_CompileFixture"));
	if (!Check.TestNull(TEXT("No previous module instance can supply this graph"), Path.ResolveObject())) return false;
	auto& Files = IFileManager::Get();
	const FString Ini = QuestPublication::ConfigDir() / TEXT("DefaultGameplayTags.ini");
	if (Files.Copy(*Ini, *(ArchiveDir / TEXT("Tags.ini"))) != COPY_OK
		|| !FPlatformFileManager::Get().GetPlatformFile().CopyDirectoryTree(*QuestPublication::RedirectDirectory(), *(ArchiveDir / TEXT("Redirects")), true)) return false;
	FAssetRegistryModule::GetRegistry().ScanFilesSynchronous({File}, true);
	FString Before, After;
	TArray<FString> Sources;
	if (!FFileHelper::LoadFileToString(Before, *Ini)
		|| !FFileHelper::LoadFileToStringArray(Sources, *(ArchiveDir / TEXT("Source.txt"))) || Sources.Num() != 2) return false;
	// Recreate the normal startup inputs for this isolated mount, including the stale INI.
	const auto Asset = FAssetRegistryModule::GetRegistry().GetAssetByObjectPath(Path);
	TArray<FString> Compiled;
	Asset.GetTagValueRef<FString>(TEXT("CompiledQuestTags")).ParseIntoArray(Compiled, TEXT("|"), true);
	TArray<FName> Names;
	for (const FString& Name : Compiled) Names.Add(FName(*Name));
	if (!Check.TestTrue(TEXT("The saved graph exported its startup tags"), Names.Num() > 0)) return false;
	ISimpleQuestEditorModule::Get().RegisterCompiledTags(Asset.PackageName.ToString(), Names);
	auto& Settings = GetMutableDefault<UGameplayTagsSettings>()->GameplayTagRedirects;
	TArray<FName> Keys;
	for (const FString& Pair : Sources)
	{
		if (!Check.TestTrue(TEXT("The first process left its redirect on disk"), Before.Contains(Pair))) return false;
		FString OldName, NewName;
		const FString Entry = Before.Mid(Before.Find(Pair));
		if (!FParse::Value(*Entry, TEXT("OldTagName="), OldName) || !FParse::Value(*Entry, TEXT("NewTagName="), NewName)) return false;
		auto& Stale = Settings.AddDefaulted_GetRef();
		Stale.OldTagName = FName(*OldName);
		Stale.NewTagName = FName(*NewName);
		Keys.Add(Stale.OldTagName);
	}
	UGameplayTagsManager::Get().EditorRefreshGameplayTagTree();
	auto& Platform = FPlatformFileManager::Get().GetPlatformFile();
	if (!Platform.SetReadOnly(*Ini, true)) return false;
	Check.AddExpectedMessagePlain(TEXT("WriteGameplayTagRedirects: failed to write"), EAutomationExpectedMessageFlags::Contains, 1);
	QuestPublication::RecoverUndoWrites();
	if (!Platform.SetReadOnly(*Ini, false)) return false;
	Check.TestTrue(TEXT("The original redirect stays on disk until a write succeeds"), FFileHelper::LoadFileToString(After, *Ini) && After == Before);
	const auto* Alias = Settings.FindByPredicate([&](const auto& R) { return R.OldTagName == Keys[0]; });
	Check.TestTrue(TEXT("Live redirects match the saved graph while the INI is still locked"),
		(bIntermediate ? Alias && Alias->NewTagName == Keys[1] : !Alias)
		&& !Settings.ContainsByPredicate([&](const auto& R) { return R.OldTagName == Keys[1]; }));
	if (!FSimpleQuestEditorUtilities::FlushPendingTagRedirectUndo()) return false;
	FString Target;
	return Check.TestTrue(TEXT("The same projection reaches disk in a fresh process"),
		Path.ResolveObject() && FFileHelper::LoadFileToString(After, *Ini) && !After.Contains(Sources[1])
		&& (bIntermediate ? After.Contains(Sources[0]) && FParse::Value(*After.Mid(After.Find(Sources[0])),
			TEXT("NewTagName="), Target) && FName(*Target) == Keys[1] : !After.Contains(Sources[0])));
}
class FQuestResolver_TagRenameUndo : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestResolver_TagRenameUndo::RunVariant(const FString& Scenario)
{
	using namespace QuestRenameUndo;
	const auto* Example = MakeArrayView(Cases).FindByPredicate([&](const FExample& Item) { return Scenario == Item.Name; });
	if (!TestNotNull(TEXT("Known rename history"), Example)) return false;
	const EIni WriteMode = Example->Ini;
	const EOpen Open = Example->Open;
	const EEdit AuthorEdit = Example->Edit;
	// Supply the same fresh GUID to a writer and then to a separate editor via -QuestUndoRestart=<guid>.
	FGuid Probe;
	FString ProbeArg;
	const bool bProcessProbe = WriteMode == EIni::ReadOnlyUndo && Example->Save == ESave::Yes
		&& FParse::Value(FCommandLine::Get(), TEXT("QuestUndoRestart="), ProbeArg)
		&& FGuid::Parse(ProbeArg, Probe) && Probe.IsValid();
	const FString ID = TEXT("TagRenameUndo_") + (bProcessProbe ? Probe : FGuid::NewGuid()).ToString(EGuidFormats::Digits);
	const bool bContainerEdit = AuthorEdit == EEdit::Container;
	const bool bRowMove = AuthorEdit == EEdit::RowName;
	const bool bPartialIni = WriteMode == EIni::Partial;
	const bool bFreshDestination = AuthorEdit == EEdit::NewDestination;
	if (bFreshDestination) UGameplayTagsManager::Get().SetShouldUnloadTagsOverride(true);
	ON_SCOPE_EXIT
	{
		if (bFreshDestination) UGameplayTagsManager::Get().ClearShouldUnloadTagsOverride();
	};
	const bool bWhileUndone = Open == EOpen::WhileUndone;
	const bool bLateSource = bWhileUndone && bFreshDestination;
	const bool bOpenBetween = (bWhileUndone && !bLateSource) || Open == EOpen::BeforeRetry;
	const bool bSaveRecipientBeforeRetry = bOpenBetween && Example->Save == ESave::Yes;
	const bool bBehindUndo = WriteMode == EIni::PendingUndo;
	const bool bDirectOwner = AuthorEdit == EEdit::Direct;
	const bool bExplicitOrder = bFreshDestination || AuthorEdit == EEdit::Ordered;
	const bool bCheckReplay = bDirectOwner || bExplicitOrder;
	const bool bAuthoredBetween = bCheckReplay || bRowMove || bContainerEdit || AuthorEdit == EEdit::Amount;
	const FString Format = Example->Format;
	const bool bIntermediate = Scenario == TEXT("SavedIntermediateUndoAfterRestart");
	const bool bRestart = WriteMode == EIni::ReadOnlyUndo && Example->Save == ESave::Yes;
	const FString SaveRoot = TEXT("/Game/SimpleQuestAutomation/") + ID + TEXT("/");
	const FString LocalRoot = FPaths::ConvertRelativePathToFull(FPaths::DiffDir() / ID) + TEXT("/");
	FPackageName::RegisterMountPoint(SaveRoot, LocalRoot);
	ON_SCOPE_EXIT { FPackageName::UnRegisterMountPoint(SaveRoot, LocalRoot); };
	const FString ArchiveDir = LocalRoot / TEXT("PendingUndo");
	if (bProcessProbe && FPaths::DirectoryExists(ArchiveDir)) return ReadRestartFixture(*this, SaveRoot, LocalRoot, ArchiveDir, bIntermediate);
	QuestTestFixtures::FCompileFixture Fixture(*(bRestart ? SaveRoot + TEXT("QL_CompileFixture") : TEXT("/Temp/") + ID));
	Fixture.Graph->SetQuestlineID(ID);
	TArray<UQuestlineNode_Step*> Steps;
	Fixture.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	auto* Step = Steps[0];
	Step->QuestGuid = FGuid::NewGuid();
	if (bPartialIni)
	{
		if (!TestTrue(TEXT("Two independently renamed steps"), Steps.Num() == 2)) return false;
		Steps[1]->QuestGuid = FGuid::NewGuid();
	}
	const FText Original = Step->NodeLabel;
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture.Graph)) return false;
	const FGameplayTag Old = FSimpleQuestEditorUtilities::FindCompiledTagForNode(Step);
	if (!TestTrue(TEXT("The original Step has a registered tag"), Old.IsValid())) return false;
	ON_SCOPE_EXIT { FSimpleQuestEditorUtilities::RemoveGameplayTagRedirects({Old.GetTagName()}); };
	TArray<uint8> SavedReference;
	{
		FMemoryWriter Writer(SavedReference, true);
		FObjectAndNameAsStringProxyArchive Archive(Writer, false);
		FGameplayTag Tag = Old;
		FGameplayTag::StaticStruct()->SerializeItem(Archive, &Tag, nullptr);
	}
	const auto ReloadReference = [&]
	{
		FMemoryReader Reader(SavedReference, true);
		FObjectAndNameAsStringProxyArchive Archive(Reader, false);
		FGameplayTag Tag;
		FGameplayTag::StaticStruct()->SerializeItem(Archive, &Tag, nullptr);
		return Tag;
	};

	const FString TableName = bAuthoredBetween ? SaveRoot + TEXT("DT_Reference") : TEXT("/Temp/") + ID + TEXT("_Table");
	UPackage* TablePackage = CreatePackage(*TableName);
	auto* Table = NewObject<UDataTable>(TablePackage, TEXT("DT_Reference"), RF_Public | RF_Standalone | RF_Transactional);
	Table->RowStruct = FQuestTagRenameTestRow::StaticStruct();
	const FName RowName(TEXT("Row"));
	const FName DirectRowName(TEXT("DirectReference"));
	const FName ManualRowName(TEXT("ManualReference"));
	FQuestTagRenameTestRow Row;
	Row.outcome = Old;
	Row.Destinations[0] = Row.Destinations[1] = Old;
	if (bAuthoredBetween) Row.amount = 10;
	const FGameplayTag Unrelated = FGameplayTag::RequestGameplayTag(Fixture.Graph->GetCompiledIdentityTag(), false);
	if (bContainerEdit)
	{
		Row.ReferencedTags.AddTag(Unrelated);
		Row.ReferencedTags.AddTag(Old);
	}
	Table->AddRow(RowName, Row);
	ON_SCOPE_EXIT
	{
		TablePackage->SetDirtyFlag(false);
		if (bAuthoredBetween)
		{
			ResetLoaders(TablePackage);
			FAssetRegistryModule::PackageDeleted(TablePackage);
		}
	};
	const auto TableTag = [&]
	{
		const auto* Value = Table->FindRow<FQuestTagRenameTestRow>(RowName, TEXT("Tag rename test"));
		return Value ? Value->outcome : FGameplayTag();
	};
	const bool bChainedLateLoad = Open == EOpen::AfterChain;
	const bool bManualOnly = AuthorEdit == EEdit::ManualOnly;
	const bool bManualEdit = bManualOnly || AuthorEdit == EEdit::Manual;
	const bool bSaveLateAsset = Open != EOpen::Resident && Example->Save == ESave::Yes;
	const bool bSaveBetweenRenames = Open == EOpen::BetweenRenames;
	const bool bLateLoad = Open != EOpen::Resident;
	const FString LatePackageName = SaveRoot + TEXT("DT_LateReference");
	const FString LateFilename = FPackageName::LongPackageNameToFilename(LatePackageName, FPackageName::GetAssetPackageExtension());
	const FSoftObjectPath LatePath(LatePackageName + TEXT(".DT_LateReference"));
	FGameplayTag DirectDestination;
	const auto ReadLateTag = [](const UDataTable* Late, FName RowKey)
	{
		const auto* Value = Late ? Late->FindRow<FQuestTagRenameTestRow>(RowKey, TEXT("Late consumer test")) : nullptr;
		return Value ? Value->outcome : FGameplayTag();
	};
	const auto SaveLate = [&](UDataTable& Late)
	{
		FSavePackageArgs Args;
		Args.TopLevelFlags = RF_Public | RF_Standalone;
		return UPackage::SavePackage(Late.GetPackage(), &Late, *LateFilename, Args);
	};
	const auto CheckSavedUndo = [&](UDataTable& Late)
	{
		if (!TestTrue(TEXT("The restored references can be saved"), (bManualOnly || Late.GetPackage()->IsDirty()) && SaveLate(Late))) return false;
		const auto* Restored = QuestTestFixtures::ReadBack(Late);
		const auto AllFieldsMatch = [Restored](FName Key, FGameplayTag Expected)
		{
			const auto* Saved = Restored ? Restored->FindRow<FQuestTagRenameTestRow>(Key, TEXT("Reopened consumer")) : nullptr;
			return Saved && Saved->outcome == Expected && Saved->Destinations[0] == Expected && Saved->Destinations[1] == Expected;
		};
		const bool bRegularRowsIntact = bManualOnly || (AllFieldsMatch(RowName, Old) && AllFieldsMatch(DirectRowName, DirectDestination));
		const bool bRestored = TestTrue(TEXT("The separately loaded package preserves the expected references"),
			bRegularRowsIntact && (!bManualEdit || ReadLateTag(Restored, ManualRowName) == DirectDestination));

		return bRestored;
	};
	FString DestinationName = Old.ToString();
	int32 LastDot = 0;
	DestinationName.FindLastChar(TEXT('.'), LastDot);
	DestinationName = DestinationName.Left(LastDot + 1) + TEXT("Renamed");
	TUniquePtr<FScopedFixtureGameplayTags> DestinationTag;
	if (bFreshDestination)
	{
		if (!TestFalse(TEXT("The destination is not registered before Apply"),
			FGameplayTag::RequestGameplayTag(FName(*DestinationName), false).IsValid())) return false;
		DirectDestination = Unrelated;
	}
	else
	{
		DestinationTag = MakeUnique<FScopedFixtureGameplayTags>(TEXT("SimpleQuest"), TEXT("SimpleQuest"),
			std::initializer_list<FScopedFixtureGameplayTags::FBinding>{{DirectDestination, *DestinationName}});
	}
	FQuestTagRenameTestRow Direct = Row;
	Direct.outcome = DirectDestination;
	Direct.Destinations[0] = Direct.Destinations[1] = DirectDestination;
	Direct.ReferencedTags.Reset();
	const FName ControlName(TEXT("UnchangedOwner"));
	const FName ReverseName(TEXT("ReverseOrder"));
	if (bCheckReplay)
	{
		if (!TestTrue(TEXT("Fixture has valid independent references"), Unrelated.IsValid() && DirectDestination.IsValid()
			&& Unrelated != Old && DirectDestination != Old && (bFreshDestination || Unrelated != DirectDestination))) return false;
		Direct.ReferencedTags.AddTag(DirectDestination);
		Table->AddRow(ControlName, Direct);
		if (bExplicitOrder)
		{
			Row.ReferencedTags.AddTag(Old);
			Row.ReferencedTags.AddTag(Unrelated);
			Table->AddRow(RowName, Row);
			auto Reverse = Row;
			Reverse.ReferencedTags.Reset();
			Reverse.ReferencedTags.AddTag(Unrelated);
			Reverse.ReferencedTags.AddTag(Old);
			Table->AddRow(ReverseName, Reverse);
		}
	}
	Table->AddRow(DirectRowName, Direct);
	const auto SaveResidentTable = [&]
	{
		const FString Filename = FPackageName::LongPackageNameToFilename(TableName, FPackageName::GetAssetPackageExtension());
		if (!TestTrue(TEXT("The late retry fixture writes only under Saved/Diff"),
			FPaths::IsUnderDirectory(FPaths::ConvertRelativePathToFull(Filename), LocalRoot))) return false;
		FSavePackageArgs Args;
		Args.TopLevelFlags = RF_Public | RF_Standalone;
		return UPackage::SavePackage(TablePackage, Table, *Filename, Args);
	};
	if (bAuthoredBetween)
	{
		IFileManager::Get().MakeDirectory(*LocalRoot, true);
		FAssetRegistryModule::AssetCreated(Table);
		if (!TestTrue(TEXT("Save the resident consumer before Apply"), SaveResidentTable())) return false;
	}
	ON_SCOPE_EXIT
	{
		if (bLateLoad)
		{
			if (UPackage* Package = FindPackage(nullptr, *LatePackageName))
			{
				ResetLoaders(Package);
				FAssetRegistryModule::PackageDeleted(Package);
			}
			IFileManager::Get().Delete(*LateFilename);
			IFileManager::Get().DeleteDirectory(*FPaths::GetPath(LateFilename));
		}
	};
	if (bLateLoad)
	{
		UPackage* Package = CreatePackage(*LatePackageName);
		auto* Late = NewObject<UDataTable>(Package, TEXT("DT_LateReference"), RF_Public | RF_Standalone);
		Late->RowStruct = FQuestTagRenameTestRow::StaticStruct();
		if (bOpenBetween)
		{
			// This asset has never held A. The donor stays in the resident table.
			Late->AddRow(ControlName, Direct);
			Late->AddRow(DirectRowName, Direct);
		}
		else if (!bManualOnly)
		{
			Late->AddRow(RowName, Row);
			Late->AddRow(DirectRowName, Direct);
		}
		if (bManualEdit) Late->AddRow(ManualRowName, Row);
		FAssetRegistryModule::AssetCreated(Late);
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(LateFilename), true);
		if (!TestTrue(TEXT("Save the late consumer with its original references"), SaveLate(*Late))) return false;
		FAssetRegistryModule::GetRegistry().ScanFilesSynchronous({FPaths::ConvertRelativePathToFull(LateFilename)}, true);
		Package->SetDirtyFlag(false);
		if (bManualEdit)
		{
			const FScopedTransaction Edit(INVTEXT("Set the row to the destination manually"));
			Late->SetFlags(RF_Transactional);
			Late->Modify();
			Late->AddRow(ManualRowName, Direct);
		}
		else
		{
			TStrongObjectPtr<UQuestlineGraph> KeepQuest(Fixture.Graph);
			TStrongObjectPtr<UDataTable> KeepControl(Table);
			const TArray<UPackage*> ToUnload{Package};
			UPackageTools::FUnloadPackageParams Unload(ToUnload);
			Unload.bResetTransBuffer = false;
			if (!TestTrue(TEXT("The consumer package is unloaded before publishing the rename"),
				UPackageTools::UnloadPackages(Unload) && LatePath.ResolveObject() == nullptr)) return false;
		}
	}
	const FGameplayTag OtherOld = bPartialIni ? FSimpleQuestEditorUtilities::FindCompiledTagForNode(Steps[1]) : FGameplayTag();
	ON_SCOPE_EXIT
	{
		if (bPartialIni && OtherOld.IsValid()) FSimpleQuestEditorUtilities::RemoveGameplayTagRedirects({OtherOld.GetTagName()});
	};
	const FText Renamed = FText::FromString(TEXT("Renamed"));
	auto& Module = ISimpleQuestEditorModule::Get();
	const auto RetryPublication = [&Module] { Module.BeginCompileBatch(); Module.EndCompileBatch(); };
	FReviewedRename Primary(*Fixture.Graph, Format);
	if (!Primary.Prepare(*Step, Renamed, bPartialIni ? Steps[1] : nullptr)) { AddError(Primary.Error); return false; }
	const bool bSecondRename = AuthorEdit == EEdit::RenameAgain;
	const bool bRetry = WriteMode == EIni::Busy || bPartialIni || bBehindUndo;
	const bool bUndoFileLocked = WriteMode == EIni::ReadOnlyUndo;
	const FString TagConfig = QuestPublication::ConfigDir() / TEXT("DefaultGameplayTags.ini");
	auto& Platform = FPlatformFileManager::Get().GetPlatformFile();
	const bool bOriginalReadOnly = Platform.IsReadOnly(*TagConfig);
	ON_SCOPE_EXIT { if (bRetry || bUndoFileLocked) Platform.SetReadOnly(*TagConfig, bOriginalReadOnly); };
	// T0 belongs to a different graph. Its Undo cannot reach disk while the file is read-only.
	TUniquePtr<QuestTestFixtures::FCompileFixture> Earlier;
	FGameplayTag PriorOld;
	const auto PriorOnDisk = [&]
	{
		FString TextOnDisk;
		return PriorOld.IsValid() && FFileHelper::LoadFileToString(TextOnDisk, *TagConfig)
			&& TextOnDisk.Contains(FString::Printf(TEXT("OldTagName=\"%s\""), *PriorOld.ToString()));
	};
	ON_SCOPE_EXIT
	{
		if (bBehindUndo && PriorOld.IsValid())
		{
			Platform.SetReadOnly(*TagConfig, bOriginalReadOnly);
			FSimpleQuestEditorUtilities::FlushPendingTagRedirectUndo();
			FSimpleQuestEditorUtilities::RemoveGameplayTagRedirects({PriorOld.GetTagName()});
		}
	};
	if (bBehindUndo)
	{
		Earlier = MakeUnique<QuestTestFixtures::FCompileFixture>(*(TEXT("/Temp/") + ID + TEXT("_Earlier")));
		Earlier->Graph->SetQuestlineID(ID + TEXT("_Earlier"));
		TArray<UQuestlineNode_Step*> OtherSteps;
		Earlier->Graph->QuestlineEdGraph->GetNodesOfClass(OtherSteps);
		if (OtherSteps.IsEmpty()) return false;
		auto* PriorStep = OtherSteps[0];
		PriorStep->QuestGuid = FGuid::NewGuid();
		FQuestlineGraphCompiler EarlierCompiler;
		if (!EarlierCompiler.Compile(Earlier->Graph)) return false;
		PriorOld = FSimpleQuestEditorUtilities::FindCompiledTagForNode(PriorStep);
		if (!TestTrue(TEXT("Distinct source of the earlier operation"), PriorOld.IsValid() && PriorOld != Old)) return false;
		FReviewedRename Prior(*Earlier->Graph, Format);
		if (!Prior.Prepare(*PriorStep, INVTEXT("EarlierRenamed")) || !Prior.Apply()) return false;
		if (!TestTrue(TEXT("T0 was published before locking the INI"), PriorOnDisk())) return false;
	}
	if (bRetry)
	{
		if (!TestTrue(TEXT("Make the tag INI temporarily unwritable"), Platform.SetReadOnly(*TagConfig, true))) return false;
		AddExpectedMessagePlain(TEXT("WriteGameplayTagRedirects: failed to write"), EAutomationExpectedMessageFlags::Contains, bBehindUndo ? 0 : 1);
		if (bBehindUndo && !TestTrue(TEXT("T0 Undo still needs the INI while T1 starts"),
			GEditor->UndoTransaction() && PriorOnDisk() && FSimpleQuestEditorUtilities::HasPendingTagRedirectUndo())) return false;
	}
	if (!Primary.Apply()) return false;
	if (bBehindUndo && !TestTrue(TEXT("The older write is still pending after T1"),
		PriorOnDisk() && FSimpleQuestEditorUtilities::HasPendingTagRedirectUndo())) return false;
	const FGameplayTag New = FSimpleQuestEditorUtilities::FindCompiledTagForNode(Step);
	const auto HasCompiledExport = [&](FGameplayTag Tag)
	{
		const auto* Node = Fixture.Graph->GetCompiledNodes().FindRef(Tag.GetTagName()).Get();
		return Node && Node->GetOuter() == Fixture.Graph && Node->GetAuthoredNodeGuid() == Step->QuestGuid;
	};
	if (bRetry)
	{
		if (!bAuthoredBetween && !Platform.SetReadOnly(*TagConfig, bOriginalReadOnly)) return false;
		TestEqual(TEXT("The failed write leaves the live reference alone"), TableTag(), Old);
		TestEqual(TEXT("The failed write leaves the cold reference alone"), ReloadReference(), Old);
	}
	if (bLateLoad && !bManualEdit && !TestNull(TEXT("Publishing a rename leaves an unloaded consumer unloaded"),
		LatePath.ResolveObject())) return false;
	if (bSecondRename)
	{
		ON_SCOPE_EXIT { FSimpleQuestEditorUtilities::RemoveGameplayTagRedirects({New.GetTagName()}); };
		UDataTable* Late = nullptr;
		if (bSaveBetweenRenames)
		{
			if (bRetry)
			{
				RetryPublication();
			}
			Late = Cast<UDataTable>(LatePath.TryLoad());
			if (!TestTrue(TEXT("The table opens against the first published name"),
				Late && ReadLateTag(Late, RowName) == New && ReadLateTag(Late, DirectRowName) == DirectDestination)) return false;
		}
		FReviewedRename Next(*Fixture.Graph, TEXT("TSV"));
		if (!Next.Prepare(*Step, INVTEXT("RenamedAgain")) || !Next.Apply()) return false;
		const FGameplayTag Latest = FSimpleQuestEditorUtilities::FindCompiledTagForNode(Step);
		TestTrue(TEXT("The original saved name resolves through both publications"), Latest != New && TableTag() == Latest && ReloadReference() == Latest);
		if (bChainedLateLoad) Late = Cast<UDataTable>(LatePath.TryLoad());
		if (bLateLoad && !TestTrue(TEXT("Both rows follow the entire redirect chain"),
			Late && ReadLateTag(Late, RowName) == Latest && ReadLateTag(Late, DirectRowName) == Latest)) return false;
		if (bSaveBetweenRenames)
		{
			if (!TestTrue(TEXT("The table is explicitly saved at the second name"), SaveLate(*Late))) return false;
			FAssetRegistryModule::GetRegistry().ScanFilesSynchronous({FPaths::ConvertRelativePathToFull(LateFilename)}, true);
			Late->GetPackage()->SetDirtyFlag(false);
		}
		TestTrue(TEXT("One Undo restores the first publication, including its earlier retry"),
			GEditor->UndoTransaction() && TableTag() == New && ReloadReference() == New && HasCompiledExport(New));
		if (Late) TestTrue(TEXT("Both references go back to the first destination"),
			ReadLateTag(Late, RowName) == New && ReadLateTag(Late, DirectRowName) == DirectDestination);
		TestTrue(TEXT("A second Undo restores the original owner and reference"),
			GEditor->UndoTransaction() && TableTag() == Old && ReloadReference() == Old && HasCompiledExport(Old));
		if (Late) TestTrue(TEXT("A second Undo preserves the genuine intermediate name in the late consumer"),
			ReadLateTag(Late, RowName) == Old && ReadLateTag(Late, DirectRowName) == DirectDestination);
		if (bSaveBetweenRenames && !CheckSavedUndo(*Late)) return false;
		TestTrue(TEXT("The first Redo restores only the first rename"),
			GEditor->RedoTransaction() && TableTag() == New && ReloadReference() == New
			&& (!Late || (ReadLateTag(Late, RowName) == New && ReadLateTag(Late, DirectRowName) == DirectDestination)));
		return TestTrue(TEXT("The second Redo restores the final name for both references"),
			GEditor->RedoTransaction() && TableTag() == Latest && ReloadReference() == Latest
			&& (!Late || (ReadLateTag(Late, RowName) == Latest && ReadLateTag(Late, DirectRowName) == Latest)));
	}
	if (bRetry)
	{
		QuestTestFixtures::FCompileFixture Peer(*(TEXT("/Temp/") + ID + TEXT("_Peer")));
		Peer.Graph->SetQuestlineID(ID + TEXT("_Peer"));
		const auto CompilePeer = [&]
		{
			int32 Count = 0;
			return Module.CompileQuestlineAndNeighborhood(Peer.Graph, Count) && Count > 0;
		};
		if (bCheckReplay)
		{
			if (!TestTrue(TEXT("The authored destination is the new compiled tag"),
				bFreshDestination ? New.GetTagName() == FName(*DestinationName) : New == DirectDestination)) return false;
			const auto Read = [](const UDataTable* Asset, FName Name) -> const FQuestTagRenameTestRow*
			{
				return Asset ? Asset->FindRow<FQuestTagRenameTestRow>(Name, TEXT("Retry ownership")) : nullptr;
			};
			const auto IsDirect = [&](const FQuestTagRenameTestRow* Value, int32 Amount)
			{
				return Value && Value->outcome == DirectDestination && Value->amount == Amount
					&& Value->ReferencedTags.Num() == 1 && Value->ReferencedTags.HasTagExact(DirectDestination);
			};
			UDataTable* Recipient = Table;
			if (bLateSource)
			{
				if (!GEditor->UndoTransaction()) return false;
				Recipient = Cast<UDataTable>(LatePath.TryLoad());
				if (!TestTrue(TEXT("Open the source while the destination is unregistered"),
					Recipient && ReadLateTag(Recipient, RowName) == Old &&
					!FGameplayTag::RequestGameplayTag(FName(*DestinationName), false).IsValid())) return false;
				if (!GEditor->RedoTransaction()) return false;
			}
			if (bOpenBetween)
			{
				if (bWhileUndone && !TestTrue(TEXT("Undo unpublished T1"), GEditor->UndoTransaction())) return false;
				Recipient = Cast<UDataTable>(LatePath.TryLoad());
				if (bWhileUndone && !TestTrue(TEXT("Redo T1 with the new recipient visible"), GEditor->RedoTransaction())) return false;
				if (!TestTrue(TEXT("Open the B-only consumer after failed T1 and before T2"),
					Recipient && Recipient != Table && !Recipient->GetPackage()->IsDirty()
					&& Recipient->GetRowMap().Num() == 2 && IsDirect(Read(Recipient, DirectRowName), 10)
					&& IsDirect(Read(Recipient, ControlName), 10))) return false;
				Recipient->SetFlags(RF_Transactional);
			}
			const auto CheckRecipient = [&](const UDataTable* Asset, int32 Amount, const TCHAR* Stage)
			{
				const auto* Value = Read(Asset, DirectRowName);
				const FString Prefix = FString(Stage) + TEXT(" / recipient / ");
				TestTrue(*(Prefix + TEXT("direct scalar B")), Value && Value->outcome == New);
				TestTrue(*(Prefix + TEXT("only B in container")), Value && Value->ReferencedTags.Num() == 1
					&& Value->ReferencedTags.HasTagExact(New));
				TestTrue(*(Prefix + TEXT("amount")), Value && Value->amount == Amount);
				TestTrue(*(Prefix + TEXT("untouched B")), IsDirect(Read(Asset, ControlName), 10));
			};
			const auto ExactPair = [](const FQuestTagRenameTestRow* Value, FGameplayTag First, FGameplayTag Second)
			{
				if (!Value) return false;
				const auto& Explicit = Value->ReferencedTags.GetGameplayTagArray();
				return Explicit.Num() == 2 && Explicit[0] == First && Explicit[1] == Second;
			};
			const auto CheckTable = [&](const UDataTable* Asset, FGameplayTag Expected, int32 DirectAmount, const TCHAR* Stage)
			{
				const auto* Source = Read(Asset, RowName);
				const auto* Destination = Read(Asset, DirectRowName);
				const FString Prefix = FString(Stage) + TEXT(" / ");
				TestTrue(*(Prefix + TEXT("source tag")), Source && Source->outcome == Expected);
				TestTrue(*(Prefix + TEXT("untouched direct reference")), IsDirect(Read(Asset, ControlName), 10));
				TestTrue(*(Prefix + TEXT("direct scalar and amount")), Destination && Destination->outcome == DirectDestination
					&& Destination->amount == DirectAmount);
				TestTrue(*(Prefix + TEXT("direct container holds only the original tag")), Destination && Destination->ReferencedTags.Num() == 1
					&& Destination->ReferencedTags.HasTagExact(DirectDestination));
				if (bExplicitOrder)
				{
					TestTrue(*(Prefix + TEXT("source first")), ExactPair(Source, Expected, Unrelated));
					TestTrue(*(Prefix + TEXT("source last")), ExactPair(Read(Asset, ReverseName), Unrelated, Expected));
				}
			};
			CheckTable(Table, Old, 10, TEXT("Pending"));
			if (HasAnyErrors()) return false;
			if (bDirectOwner)
			{
				const FScopedTransaction EditDirectReference(INVTEXT("Copy a tag into a direct reference"));
				FDataTableEditorUtils::BroadcastPreChange(Recipient, FDataTableEditorUtils::EDataTableChangeInfo::RowData);
				Recipient->Modify();
				auto Edited = *Read(Recipient, DirectRowName);
				Edited.amount = 60;
				Edited.outcome = TableTag();
				Edited.ReferencedTags.AddTag(Edited.outcome);
				Recipient->AddRow(DirectRowName, Edited);
				FDataTableEditorUtils::BroadcastPostChange(Recipient, FDataTableEditorUtils::EDataTableChangeInfo::RowData);
				const auto* Temp = Read(Recipient, DirectRowName);
				if (!TestTrue(TEXT("T2 copied A into a genuine B row"), Temp && Temp->amount == 60 && Temp->outcome == Old
					&& Temp->ReferencedTags.Num() == 2 && Temp->ReferencedTags.HasTagExact(Old)
					&& Temp->ReferencedTags.HasTagExact(New))) return false;
			}
			if (bSaveRecipientBeforeRetry && !TestTrue(TEXT("Save the temporary copy before retrying"), SaveLate(*Recipient))) return false;
			if (!Platform.SetReadOnly(*TagConfig, bOriginalReadOnly) || !CompilePeer()) return false;
			CheckTable(Table, New, bDirectOwner && !bOpenBetween ? 60 : 10, TEXT("Retry"));
			if (bOpenBetween) CheckRecipient(Recipient, 60, TEXT("Retry"));
			if (bBehindUndo && !TestTrue(TEXT("The same Compile flushed T0"),
				!PriorOnDisk() && !FSimpleQuestEditorUtilities::HasPendingTagRedirectUndo())) return false;
			if (!TestTrue(TEXT("The redirect is active after retry"), ReloadReference() == New && HasCompiledExport(New))
				|| HasAnyErrors()) return false;
			if (bDirectOwner && !TestTrue(TEXT("T2 undo restores the original direct B"),
				GEditor->UndoTransaction() && IsDirect(Read(Recipient, DirectRowName), 10))) return false;
			FString IndependentLine;
			if (bPartialIni)
			{
				// Model a second writer changing only the other step's test-owned redirect.
				const FName OtherNew(*(DestinationName.Left(LastDot + 1) + TEXT("SecondRenamed")));
				const auto* OtherExport = Fixture.Graph->GetCompiledNodes().FindRef(OtherNew).Get();
				if (!TestTrue(TEXT("Second pair is independent"), OtherOld.IsValid() && OtherExport
					&& OtherExport->GetAuthoredNodeGuid() == Steps[1]->QuestGuid && OtherExport->GetOuter() == Fixture.Graph
					&& OtherOld != Old && OtherNew != New.GetTagName() && OtherOld.GetTagName() != OtherNew && OtherNew != Unrelated.GetTagName())) return false;
				const auto LineFor = [&](FName Destination)
				{
					return FString::Printf(TEXT("+GameplayTagRedirects=(OldTagName=\"%s\",NewTagName=\"%s\")"),
						*OtherOld.ToString(), *Destination.ToString());
				};
				const FString PublishedLine = LineFor(OtherNew);
				IndependentLine = LineFor(Unrelated.GetTagName());
				FString Ini;
				if (!TestTrue(TEXT("The same retry published both names"), FFileHelper::LoadFileToString(Ini, *TagConfig)
					&& Ini.Contains(PublishedLine) && Ini.Contains(FString::Printf(TEXT("OldTagName=\"%s\""), *Old.ToString())))) return false;
				if (!TestTrue(TEXT("Change exactly one fixture redirect outside the transaction"),
					Ini.ReplaceInline(*PublishedLine, *IndependentLine, ESearchCase::CaseSensitive) == 1
					&& FFileHelper::SaveStringToFile(Ini, *TagConfig))) return false;
				AddExpectedMessagePlain(TEXT("Cannot restore redirect"), EAutomationExpectedMessageFlags::Contains, 0);
			}
			const auto CheckReplay = [&](bool bUndo, const TCHAR* Stage)
			{
				if (!TestTrue(Stage, bUndo ? GEditor->UndoTransaction() : GEditor->RedoTransaction())) return false;
				const FGameplayTag Expected = bUndo ? Old : New;
				TestTrue(TEXT("Export and published name agree"), HasCompiledExport(Expected) && ReloadReference() == Expected);
				CheckTable(Table, Expected, 10, Stage);
				if (bFreshDestination && bUndo)
					TestFalse(TEXT("Undo removes the compiler-owned destination from the tag tree"),
						FGameplayTag::RequestGameplayTag(FName(*DestinationName), false).IsValid());
				if (bOpenBetween) CheckRecipient(Recipient, 10, Stage);
				if (bLateSource)
				{
					const auto* Loaded = Read(Recipient, RowName);
					TestTrue(TEXT("Late reference follows the actual publication, including both static array elements"),
						Loaded && Loaded->outcome == Expected && Loaded->Destinations[0] == Expected
						&& Loaded->Destinations[1] == Expected && ExactPair(Loaded, Expected, Unrelated));
				}
				return true;
			};
			if (!CheckReplay(true, TEXT("Undo T1")) || !SaveResidentTable()) return false;
			const auto* Saved = QuestTestFixtures::ReadBack(*Table);
			if (!TestNotNull(TEXT("Read saved Undo package"), Saved)) return false;
			CheckTable(Saved, Old, 10, TEXT("Saved Undo T1"));
			if (bOpenBetween)
			{
				if (!TestTrue(TEXT("Save the independent consumer after Undo T1"), SaveLate(*Recipient))) return false;
				const auto* SavedRecipient = QuestTestFixtures::ReadBack(*Recipient);
				if (!TestNotNull(TEXT("Read independent recipient from disk"), SavedRecipient)) return false;
				CheckRecipient(SavedRecipient, 10, TEXT("Saved Undo T1"));
			}
			if (bPartialIni)
			{
				const auto CheckPartialFile = [&](bool bPublished)
				{
					FString ActualIni;
					const FString Owned = FString::Printf(TEXT("OldTagName=\"%s\""), *Old.ToString());
					TestTrue(TEXT("Only the first redirect follows the transaction, the independent update survives"),
						FFileHelper::LoadFileToString(ActualIni, *TagConfig) && ActualIni.Contains(IndependentLine)
						&& ActualIni.Contains(Owned) == bPublished);
				};
				CheckPartialFile(false);
				if (!CheckReplay(false, TEXT("Redo T1 with the other redirect owned externally"))) return false;
				CheckPartialFile(true);
				if (!CheckReplay(true, TEXT("Undo T1 again with the external change"))) return false;
				CheckPartialFile(false);
				return !HasAnyErrors();
			}
			if (!CheckReplay(false, TEXT("Redo T1")) || !CheckReplay(true, TEXT("Undo T1 again"))
				|| !CheckReplay(false, TEXT("Redo T1 again"))) return false;
			if (bDirectOwner)
			{
				if (!TestTrue(TEXT("Redo T2"), GEditor->RedoTransaction())) return false;
				CheckTable(Table, New, bOpenBetween ? 10 : 60, TEXT("Redo T2"));
				if (bOpenBetween) CheckRecipient(Recipient, 60, TEXT("Redo T2"));
			}
			return !HasAnyErrors();
		}
		if (bRowMove)
		{
			const FName NewRow(TEXT("AuthorRenamedRow"));
			if (!TestTrue(TEXT("Rename the row via the same transaction as the DataTable editor"),
				FDataTableEditorUtils::RenameRow(Table, RowName, NewRow))) return false;
			if (!Platform.SetReadOnly(*TagConfig, bOriginalReadOnly)) return false;
			if (!TestTrue(TEXT("Public Compile retries the migration on the renamed row"),
				CompilePeer() && ReadLateTag(Table, NewRow) == New && !Table->GetRowMap().Contains(RowName))) return false;
			if (!TestTrue(TEXT("Both native Undos restore the authored name and original tag"),
				GEditor->UndoTransaction() && GEditor->UndoTransaction() && TableTag() == Old && HasCompiledExport(Old))) return false;
			if (!TestTrue(TEXT("Redo T1 restores the graph while the row still has its original name"),
				GEditor->RedoTransaction() && Table->GetRowMap().Contains(RowName) && HasCompiledExport(New))) return false;
			TestEqual(TEXT("The live row refers to the canonical tag after only Redo T1"), TableTag(), New);
			if (!TestTrue(TEXT("Save the table after redoing only the graph rename"), SaveResidentTable())) return false;
			const auto* Restored = QuestTestFixtures::ReadBack(*Table);
			TestTrue(TEXT("Separately reloading the saved table resolves the original row to the canonical tag"),
				ReadLateTag(Restored, RowName) == New && ReadLateTag(Restored, DirectRowName) == DirectDestination);
			TestTrue(TEXT("Redo of the separate row edit restores the renamed row with the canonical tag"),
				GEditor->RedoTransaction() && ReadLateTag(Table, NewRow) == New && !Table->GetRowMap().Contains(RowName));
			return !HasAnyErrors();
		}
		if (bAuthoredBetween)
		{
			const auto ReadAmount = [&]
			{
				const auto* Current = Table->FindRow<FQuestTagRenameTestRow>(RowName, TEXT("Authored amount"));
				return Current ? Current->amount : INDEX_NONE;
			};
			{
				const FScopedTransaction Author(INVTEXT("Set an independent amount in the table"));
				FDataTableEditorUtils::BroadcastPreChange(Table, FDataTableEditorUtils::EDataTableChangeInfo::RowData);
				Table->Modify();
				auto Edited = *Table->FindRow<FQuestTagRenameTestRow>(RowName, TEXT("Edit the amount"));
				Edited.amount = 60;
				if (bContainerEdit) Edited.ReferencedTags.AddTag(DirectDestination);
				Table->AddRow(RowName, Edited);
				FDataTableEditorUtils::BroadcastPostChange(Table, FDataTableEditorUtils::EDataTableChangeInfo::RowData);
			}
			const auto HasTagSet = [&, Unrelated](const FQuestTagRenameTestRow* Value, FGameplayTag Expected)
			{
				return !bContainerEdit || (Value && Value->ReferencedTags.Num() == 2
					&& Value->ReferencedTags.HasTagExact(Unrelated) && Value->ReferencedTags.HasTagExact(Expected));
			};
			const auto LiveRow = [&] { return Table->FindRow<FQuestTagRenameTestRow>(RowName, TEXT("Authored tag set")); };
			if (!Platform.SetReadOnly(*TagConfig, bOriginalReadOnly)) return false;
			if (!TestTrue(TEXT("The public compile retries the redirect and leaves the authored amount alone"),
				CompilePeer() && TableTag() == New && ReadAmount() == 60 && HasTagSet(LiveRow(), New))) return false;
			if (!TestTrue(TEXT("The first Undo restores the independent amount"),
				GEditor->UndoTransaction() && ReadAmount() == 10)) return false;
			TestTrue(TEXT("Undo of the rename restores its tag and leaves the separate amount undone"),
				GEditor->UndoTransaction() && TableTag() == Old && ReadAmount() == 10 && HasCompiledExport(Old)
				&& ReloadReference() == Old && ReadLateTag(Table, DirectRowName) == DirectDestination
				&& HasTagSet(LiveRow(), Old));
			if (!TestTrue(TEXT("The restored row can be saved"), SaveResidentTable())) return false;
			const auto* Reread = QuestTestFixtures::ReadBack(*Table);
			const auto* RereadRow = Reread ? Reread->FindRow<FQuestTagRenameTestRow>(RowName, TEXT("Saved Undo")) : nullptr;
			TestTrue(TEXT("The separately loaded table has the original tag and amount, and keeps the genuine destination"),
				RereadRow && RereadRow->outcome == Old && RereadRow->amount == 10
				&& ReadLateTag(Reread, DirectRowName) == DirectDestination && HasTagSet(RereadRow, Old));
			TestTrue(TEXT("Redo of the rename changes only its tag"),
				GEditor->RedoTransaction() && TableTag() == New && ReadAmount() == 10 && HasCompiledExport(New)
				&& ReloadReference() == New && ReadLateTag(Table, DirectRowName) == DirectDestination);
			if (bContainerEdit)
				TestTrue(TEXT("Redo of the rename projects the original tag even when the independently added destination is absent"),
					HasTagSet(LiveRow(), New));
			TestTrue(TEXT("The author's own Redo restores its independent amount"),
				GEditor->RedoTransaction() && TableTag() == New && ReadAmount() == 60
				&& ReadLateTag(Table, DirectRowName) == DirectDestination);
			if (bContainerEdit)
			{
				TestTrue(TEXT("A second Undo reverses the replacement as it occurred during the preceding Redo"),
					GEditor->UndoTransaction() && GEditor->UndoTransaction() && HasTagSet(LiveRow(), Old));
			}
			return !HasAnyErrors();
		}
		if (AuthorEdit != EEdit::UndoFirst)
		{
			if (!Compiler.Compile(Peer.Graph)) return false;
			{
				const FScopedTransaction Transaction(INVTEXT("Edit a separate questline"));
				auto* PeerNode = Peer.Graph->QuestlineEdGraph->Nodes[0].Get();
				PeerNode->Modify();
				PeerNode->NodePosX += 50;
				if (!CompilePeer()) return false;
			}
			if (!TestTrue(TEXT("Undo of the separate asset keeps the retried rename"), GEditor->UndoTransaction()
				&& TableTag() == New && ReloadReference() == New)) return false;
		}
		else
		{
			if (!TestTrue(TEXT("Undo the unpublished edit before the writer can retry"), GEditor->UndoTransaction()
				&& CompilePeer() && TableTag() == Old && ReloadReference() == Old)) return false;
			if (!TestTrue(TEXT("Redo makes this edit eligible for its own retry again"), GEditor->RedoTransaction()
				&& CompilePeer() && TableTag() == New && ReloadReference() == New)) return false;
		}
	}
	if (!TestTrue(TEXT("Apply renames the Step and its loaded DataTable reference"),
		New.IsValid() && New != Old && Step->NodeLabel.EqualTo(Renamed) && TableTag() == New && HasCompiledExport(New))) return false;
	auto CheckDestinations = [&](FGameplayTag Expected)
	{
		const auto* Stored = Table->FindRow<FQuestTagRenameTestRow>(RowName, TEXT("Indexed destinations"));
		TestTrue(TEXT("Every element follows the same rename and undo"), Stored
			&& Stored->Destinations[0] == Expected && Stored->Destinations[1] == Expected);
	};
	CheckDestinations(New);
	TestEqual(TEXT("A cold reference follows the published rename"), ReloadReference(), New);
	auto* Late = bLateLoad ? Cast<UDataTable>(LatePath.TryLoad()) : nullptr;
	if (bManualOnly)
	{
		if (!TestTrue(TEXT("Apply never writes the sole, already-edited consumer field"),
			Late && ReadLateTag(Late, ManualRowName) == DirectDestination)) return false;
		if (bSaveLateAsset && !TestTrue(TEXT("Save the unrelated manual edit before Undo Apply"), SaveLate(*Late))) return false;
		return TestTrue(TEXT("Undo Apply leaves the earlier manual edit intact"),
			GEditor->UndoTransaction() && Step->NodeLabel.EqualTo(Original) && ReadLateTag(Late, ManualRowName) == DirectDestination)
			&& CheckSavedUndo(*Late)
			&& TestTrue(TEXT("Undo of the author's own action restores its field"),
				GEditor->UndoTransaction() && ReadLateTag(Late, ManualRowName) == Old)
			&& TestTrue(TEXT("Redo of the author's action restores the manual name"),
				GEditor->RedoTransaction() && ReadLateTag(Late, ManualRowName) == DirectDestination)
			&& TestTrue(TEXT("Redo Apply leaves the manual edit unchanged"),
				GEditor->RedoTransaction() && Step->NodeLabel.EqualTo(Renamed) && ReadLateTag(Late, ManualRowName) == DirectDestination);
	}
	if (bLateLoad && !TestTrue(TEXT("A table opened after Apply follows the redirect without becoming dirty"),
		Late && ReadLateTag(Late, RowName) == New && ReadLateTag(Late, DirectRowName) == New
		&& (bManualEdit || !Late->GetPackage()->IsDirty()))) return false;
	if (bSaveLateAsset)
	{
		if (!TestTrue(TEXT("The author explicitly saves the late consumer while the new name is in effect"), SaveLate(*Late))) return false;
		FAssetRegistryModule::GetRegistry().ScanFilesSynchronous({FPaths::ConvertRelativePathToFull(LateFilename)}, true);
		Late->GetPackage()->SetDirtyFlag(false);
	}
	const FString OldRedirect = FString::Printf(TEXT("OldTagName=\"%s\""), *Old.ToString());
	const auto HasDiskRedirect = [&]
	{
		FString Contents;
		return FFileHelper::LoadFileToString(Contents, *TagConfig) && Contents.Contains(OldRedirect);
	};
#if PLATFORM_WINDOWS
	const bool bReadDeniedOnRedo = WriteMode == EIni::DenyRedo;
	const bool bFold = WriteMode == EIni::DenyBoth;
	if (bReadDeniedOnRedo || bFold || WriteMode == EIni::DenyUndo)
	{
		if (bReadDeniedOnRedo && !TestTrue(TEXT("Undo first so Redo must recreate the redirect"),
			GEditor->UndoTransaction() && !HasDiskRedirect())) return false;
		{
			const auto File = ::CreateFileW(*FPaths::ConvertRelativePathToFull(TagConfig), GENERIC_READ, 0,
				nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (!TestTrue(TEXT("Open the existing INI exclusively"), File != INVALID_HANDLE_VALUE)) return false;
			ON_SCOPE_EXIT { ::CloseHandle(File); };
			FString Unavailable;
			if (!TestTrue(TEXT("The file exists, but even reading it is denied"), Platform.FileExists(*TagConfig)
				&& !FFileHelper::LoadFileToString(Unavailable, *TagConfig))) return false;
			AddExpectedMessagePlain(TEXT("WriteGameplayTagRedirects: failed to read"), EAutomationExpectedMessageFlags::Contains, bFold ? 2 : 1);
			if (bReadDeniedOnRedo)
			{
				TestTrue(TEXT("Redo updates live tag settings while the INI cannot be read"),
					GEditor->RedoTransaction() && TableTag() == New && ReloadReference() == New);
			}
			else
			{
				TestTrue(TEXT("Undo updates live tag settings while the INI cannot be read"),
					GEditor->UndoTransaction() && TableTag() == Old && ReloadReference() == Old);
				if (bFold) TestTrue(TEXT("The inverse edit folds into the same pending write"),
					GEditor->RedoTransaction() && TableTag() == New && ReloadReference() == New);
			}
		}
		TestEqual(TEXT("The exclusive lock leaves the preexisting disk redirect unchanged"), HasDiskRedirect(), !bReadDeniedOnRedo);
		RetryPublication();
		return TestEqual(TEXT("The next publication reconciles the disk with the editor"), HasDiskRedirect(), bReadDeniedOnRedo || bFold);
	}
#endif
	const FString NextRedirect = FString::Printf(TEXT("OldTagName=\"%s\""), *New.ToString());
	if (bRestart)
	{
		FReviewedRename Next(*Fixture.Graph, TEXT("TSV"));
		if (!Next.Prepare(*Step, INVTEXT("RenamedAgain")) || !Next.Apply()) return false;
		FString Contents;
		if (!TestTrue(TEXT("The second redirect is also on disk"), FFileHelper::LoadFileToString(Contents, *TagConfig)
			&& Contents.Contains(NextRedirect))) return false;
	}
	if (bUndoFileLocked)
	{
		if (!TestTrue(TEXT("The applied redirect is on disk before the INI is locked"), HasDiskRedirect())
			|| !TestTrue(TEXT("Make the tag INI unwritable during Undo"), Platform.SetReadOnly(*TagConfig, true))) return false;
		AddExpectedMessagePlain(TEXT("WriteGameplayTagRedirects: failed to write"), EAutomationExpectedMessageFlags::Contains, bRestart ? 0 : 1);
	}
	if (bRestart && !TestTrue(TEXT("Undo the second rename while the file is locked"),
		GEditor->UndoTransaction() && Step->NodeLabel.EqualTo(Renamed) && TableTag() == New)) return false;
	if (!bIntermediate)
	{
		TestTrue(TEXT("One Undo restores both the old label and the old table value"),
			GEditor->UndoTransaction() && Step->NodeLabel.EqualTo(Original) && TableTag() == Old);
		CheckDestinations(Old);
		TestTrue(TEXT("The old compiled object still belongs to the asset after Undo"), HasCompiledExport(Old));
		TestEqual(TEXT("The original name is registered again after Undo"), FGameplayTag::RequestGameplayTag(Old.GetTagName(), false), Old);
		TestEqual(TEXT("A cold reference agrees with the loaded table immediately after Undo"), ReloadReference(), Old);
		const auto* Genuine = Table->FindRow<FQuestTagRenameTestRow>(DirectRowName, TEXT("Genuine destination after Undo"));
		TestTrue(TEXT("Undo preserves an originally genuine destination even when the rename was retried"),
			Genuine && Genuine->outcome == DirectDestination);
		if (bLateLoad)
		{
			TestEqual(TEXT("Undo reprojects the source-backed field in the late-loaded table"), ReadLateTag(Late, RowName), Old);
			TestEqual(TEXT("Undo preserves the genuine destination field in the same package"), ReadLateTag(Late, DirectRowName), DirectDestination);
			if (bManualEdit) TestEqual(TEXT("Undo preserves the author's earlier unsaved edit"), ReadLateTag(Late, ManualRowName), DirectDestination);
			if (bSaveLateAsset)
			{
				if (!CheckSavedUndo(*Late)) return false;
			}
		}
	}
	if (bUndoFileLocked)
	{
		TestTrue(TEXT("Undo leaves the existing file intact while it is locked"), HasDiskRedirect());
		if (bRestart)
		{
			const FString File = FPackageName::LongPackageNameToFilename(Fixture.Package->GetName(), FPackageName::GetAssetPackageExtension());
			FAssetRegistryModule::AssetCreated(Fixture.Graph);
			ON_SCOPE_EXIT { ResetLoaders(Fixture.Package); FAssetRegistryModule::PackageDeleted(Fixture.Package); };
			FSavePackageArgs Args;
			Args.TopLevelFlags = RF_Public | RF_Standalone;
			IFileManager::Get().MakeDirectory(*LocalRoot, true);
			if (!TestTrue(TEXT("Save the undone graph before exiting"),
				UPackage::SavePackage(Fixture.Package, Fixture.Graph, *File, Args))) return false;
			FAssetRegistryModule::GetRegistry().ScanFilesSynchronous({File}, true);
			if (!Platform.SetReadOnly(*TagConfig, bOriginalReadOnly)) return false;
			if (bProcessProbe)
			{
				auto& Files = IFileManager::Get();
				return TestTrue(TEXT("Keep a restart fixture outside the editor's temporary configuration"),
					Files.MakeDirectory(*ArchiveDir, true) && Files.Copy(*(ArchiveDir / TEXT("Tags.ini")), *TagConfig) == COPY_OK
					&& FPlatformFileManager::Get().GetPlatformFile().CopyDirectoryTree(*(ArchiveDir / TEXT("Redirects")), *QuestPublication::RedirectDirectory(), true)
					&& FFileHelper::SaveStringToFile(OldRedirect + TEXT("\n") + NextRedirect, *(ArchiveDir / TEXT("Source.txt"))));
			}
			// Simulate a new module with no live transactions. Recovery must use the saved asset and disk state.
			auto Discard = QuestPublication::IsolateRedirectTransactions();
			QuestPublication::RecoverUndoWrites();
			RetryPublication();
			FString Contents;
			if (bIntermediate)
			{
				FString Target;
				return TestTrue(TEXT("One Undo must project every historical alias to the saved intermediate name"),
					FFileHelper::LoadFileToString(Contents, *TagConfig) && !Contents.Contains(NextRedirect) && Contents.Contains(OldRedirect)
					&& FParse::Value(*Contents.Mid(Contents.Find(OldRedirect)), TEXT("NewTagName="), Target) && Target == New.ToString());
			}
			return TestTrue(TEXT("Saving the graph after two Undos preserves both disk repairs"),
				FFileHelper::LoadFileToString(Contents, *TagConfig) && !Contents.Contains(OldRedirect) && !Contents.Contains(NextRedirect));
		}
		if (!Platform.SetReadOnly(*TagConfig, bOriginalReadOnly)) return false;
		RetryPublication();
		TestFalse(TEXT("A later publication retries the Undo write"), HasDiskRedirect());
	}
	TestTrue(TEXT("One Redo restores both new values"),
		GEditor->RedoTransaction() && Step->NodeLabel.EqualTo(Renamed) && TableTag() == New);
	TestTrue(TEXT("The new compiled object belongs to the asset after Redo"), HasCompiledExport(New));
	TestEqual(TEXT("A cold reference follows the same rename after Redo"), ReloadReference(), New);
	if (bLateLoad) return TestTrue(TEXT("Redo reprojects only the late-loaded source field"),
		ReadLateTag(Late, RowName) == New && ReadLateTag(Late, DirectRowName) == DirectDestination);

	UPackage* Package = CreatePackage(*(TEXT("/Temp/") + ID + TEXT("_Blueprint")));
	UBlueprint* BP = FKismetEditorUtilities::CreateBlueprint(AActor::StaticClass(), Package, TEXT("BP_TagReference"), BPTYPE_Normal);
	const FName OldName(TEXT("Original")), NewName(TEXT("Renamed"));
	FEdGraphPinType Type;
	Type.PinCategory = UEdGraphSchema_K2::PC_Int;
	if (!BP || BP->UbergraphPages.IsEmpty() || !FBlueprintEditorUtils::AddMemberVariable(BP, OldName, Type)) return false;
	auto* K2 = BP->UbergraphPages[0].Get();
	FGraphNodeCreator<UK2Node_VariableGet> GetCreator(*K2);
	auto* Getter = GetCreator.CreateNode();
	Getter->VariableReference.SetSelfMember(OldName);
	GetCreator.Finalize();
	FGraphNodeCreator<UK2Node_VariableSet> SetCreator(*K2);
	auto* Setter = SetCreator.CreateNode();
	Setter->VariableReference.SetSelfMember(OldName);
	SetCreator.Finalize();
	const auto NativeMatches = [&](FName Name)
	{
		return FBlueprintEditorUtils::FindNewVariableIndex(BP, Name) != INDEX_NONE
			&& Getter->GetVarName() == Name && Setter->GetVarName() == Name;
	};
	FBlueprintEditorUtils::RenameMemberVariable(BP, OldName, NewName);
	TestTrue(TEXT("Native rename updates the declaration, Get and Set together"), NativeMatches(NewName));
	TestTrue(TEXT("Native Undo rolls back both the declaration and consumers"), GEditor->UndoTransaction() && NativeMatches(OldName));
	return TestTrue(TEXT("Native Redo restores the declaration and consumers"), GEditor->RedoTransaction() && NativeMatches(NewName));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_Immediate, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.Immediate", TestFlags)
bool FQuestResolver_TagRenameUndo_Immediate::RunTest(const FString&)
{
	return RunVariant(TEXT("Immediate"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_LateLoadedPackage, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.LateLoadedPackage", TestFlags)
bool FQuestResolver_TagRenameUndo_LateLoadedPackage::RunTest(const FString&)
{
	return RunVariant(TEXT("LateLoadedPackage"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_LateLoadedThenSaved, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.LateLoadedThenSaved", TestFlags)
bool FQuestResolver_TagRenameUndo_LateLoadedThenSaved::RunTest(const FString&)
{
	return RunVariant(TEXT("LateLoadedThenSaved"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_LateLoadedThroughRenameChain, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.LateLoadedThroughRenameChain", TestFlags)
bool FQuestResolver_TagRenameUndo_LateLoadedThroughRenameChain::RunTest(const FString&)
{
	return RunVariant(TEXT("LateLoadedThroughRenameChain"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_LateOpenedAfterRetryThenSaved, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.LateOpenedAfterRetryThenSaved", TestFlags)
bool FQuestResolver_TagRenameUndo_LateOpenedAfterRetryThenSaved::RunTest(const FString&)
{
	return RunVariant(TEXT("LateOpenedAfterRetryThenSaved"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_LateOpenedBetweenRenamesThenSaved, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.LateOpenedBetweenRenamesThenSaved", TestFlags)
bool FQuestResolver_TagRenameUndo_LateOpenedBetweenRenamesThenSaved::RunTest(const FString&)
{
	return RunVariant(TEXT("LateOpenedBetweenRenamesThenSaved"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_LateSourceWhileUndone, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.LateSourceWhileUndone", TestFlags)
bool FQuestResolver_TagRenameUndo_LateSourceWhileUndone::RunTest(const FString&)
{
	return RunVariant(TEXT("LateSourceWhileUndone"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_ManualEditBeforeRenameThenSaved, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.ManualEditBeforeRenameThenSaved", TestFlags)
bool FQuestResolver_TagRenameUndo_ManualEditBeforeRenameThenSaved::RunTest(const FString&)
{
	return RunVariant(TEXT("ManualEditBeforeRenameThenSaved"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_OpenWhileUndone, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.OpenWhileUndone", TestFlags)
bool FQuestResolver_TagRenameUndo_OpenWhileUndone::RunTest(const FString&)
{
	return RunVariant(TEXT("OpenWhileUndone"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_ReadDeniedDuringRedo, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.ReadDeniedDuringRedo", TestFlags)
bool FQuestResolver_TagRenameUndo_ReadDeniedDuringRedo::RunTest(const FString&)
{
	return RunVariant(TEXT("ReadDeniedDuringRedo"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_ReadDeniedDuringUndo, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.ReadDeniedDuringUndo", TestFlags)
bool FQuestResolver_TagRenameUndo_ReadDeniedDuringUndo::RunTest(const FString&)
{
	return RunVariant(TEXT("ReadDeniedDuringUndo"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_ReadOnlyDuringUndo, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.ReadOnlyDuringUndo", TestFlags)
bool FQuestResolver_TagRenameUndo_ReadOnlyDuringUndo::RunTest(const FString&)
{
	return RunVariant(TEXT("ReadOnlyDuringUndo"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_RetryBeforeNextRename, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.RetryBeforeNextRename", TestFlags)
bool FQuestResolver_TagRenameUndo_RetryBeforeNextRename::RunTest(const FString&)
{
	return RunVariant(TEXT("RetryBeforeNextRename"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_RetryDirectOwnerBehindUndoJSON, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.RetryDirectOwnerBehindUndoJSON", TestFlags)
bool FQuestResolver_TagRenameUndo_RetryDirectOwnerBehindUndoJSON::RunTest(const FString&)
{
	return RunVariant(TEXT("RetryDirectOwnerBehindUndoJSON"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_RetryDirectOwnerOpenBetweenJSON, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.RetryDirectOwnerOpenBetweenJSON", TestFlags)
bool FQuestResolver_TagRenameUndo_RetryDirectOwnerOpenBetweenJSON::RunTest(const FString&)
{
	return RunVariant(TEXT("RetryDirectOwnerOpenBetweenJSON"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_RetryDirectOwnerOpenBetweenSavedBeforeRetryTSV, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.RetryDirectOwnerOpenBetweenSavedBeforeRetryTSV", TestFlags)
bool FQuestResolver_TagRenameUndo_RetryDirectOwnerOpenBetweenSavedBeforeRetryTSV::RunTest(const FString&)
{
	return RunVariant(TEXT("RetryDirectOwnerOpenBetweenSavedBeforeRetryTSV"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_RetryDirectOwnerTSV, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.RetryDirectOwnerTSV", TestFlags)
bool FQuestResolver_TagRenameUndo_RetryDirectOwnerTSV::RunTest(const FString&)
{
	return RunVariant(TEXT("RetryDirectOwnerTSV"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_RetryExplicitOrderFreshDestinationTSV, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.RetryExplicitOrderFreshDestinationTSV", TestFlags)
bool FQuestResolver_TagRenameUndo_RetryExplicitOrderFreshDestinationTSV::RunTest(const FString&)
{
	return RunVariant(TEXT("RetryExplicitOrderFreshDestinationTSV"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_RetryExplicitOrderJSON, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.RetryExplicitOrderJSON", TestFlags)
bool FQuestResolver_TagRenameUndo_RetryExplicitOrderJSON::RunTest(const FString&)
{
	return RunVariant(TEXT("RetryExplicitOrderJSON"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_RetryExplicitOrderPartialIniJSON, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.RetryExplicitOrderPartialIniJSON", TestFlags)
bool FQuestResolver_TagRenameUndo_RetryExplicitOrderPartialIniJSON::RunTest(const FString&)
{
	return RunVariant(TEXT("RetryExplicitOrderPartialIniJSON"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_RetryPreservesContainerAfterIndependentEdit, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.RetryPreservesContainerAfterIndependentEdit", TestFlags)
bool FQuestResolver_TagRenameUndo_RetryPreservesContainerAfterIndependentEdit::RunTest(const FString&)
{
	return RunVariant(TEXT("RetryPreservesContainerAfterIndependentEdit"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_RetryPreservesUndoneAmountJSON, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.RetryPreservesUndoneAmountJSON", TestFlags)
bool FQuestResolver_TagRenameUndo_RetryPreservesUndoneAmountJSON::RunTest(const FString&)
{
	return RunVariant(TEXT("RetryPreservesUndoneAmountJSON"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_RetryThenUndo, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.RetryThenUndo", TestFlags)
bool FQuestResolver_TagRenameUndo_RetryThenUndo::RunTest(const FString&)
{
	return RunVariant(TEXT("RetryThenUndo"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_RetryWithIndependentRowRename, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.RetryWithIndependentRowRename", TestFlags)
bool FQuestResolver_TagRenameUndo_RetryWithIndependentRowRename::RunTest(const FString&)
{
	return RunVariant(TEXT("RetryWithIndependentRowRename"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_SavedIntermediateUndoAfterRestart, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.SavedIntermediateUndoAfterRestart", TestFlags)
bool FQuestResolver_TagRenameUndo_SavedIntermediateUndoAfterRestart::RunTest(const FString&)
{
	return RunVariant(TEXT("SavedIntermediateUndoAfterRestart"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_SavedUndoAfterRestart, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.SavedUndoAfterRestart", TestFlags)
bool FQuestResolver_TagRenameUndo_SavedUndoAfterRestart::RunTest(const FString&)
{
	return RunVariant(TEXT("SavedUndoAfterRestart"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_UndoRedoWhileReadDenied, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.UndoRedoWhileReadDenied", TestFlags)
bool FQuestResolver_TagRenameUndo_UndoRedoWhileReadDenied::RunTest(const FString&)
{
	return RunVariant(TEXT("UndoRedoWhileReadDenied"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_UndoThenRetry, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.UndoThenRetry", TestFlags)
bool FQuestResolver_TagRenameUndo_UndoThenRetry::RunTest(const FString&)
{
	return RunVariant(TEXT("UndoThenRetry"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_UntouchedManualEdit, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.UntouchedManualEdit", TestFlags)
bool FQuestResolver_TagRenameUndo_UntouchedManualEdit::RunTest(const FString&)
{
	return RunVariant(TEXT("UntouchedManualEdit"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_TagRenameUndo_UntouchedManualEditThenSaved, FQuestResolver_TagRenameUndo, "SimpleQuest.Resolver.Apply.TagRenameUndo.UntouchedManualEditThenSaved", TestFlags)
bool FQuestResolver_TagRenameUndo_UntouchedManualEditThenSaved::RunTest(const FString&)
{
	return RunVariant(TEXT("UntouchedManualEditThenSaved"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_ApplyCompiledLabel, "SimpleQuest.Resolver.Apply.CompiledLabelRejectionKeepsCurrentName", TestFlags)
bool FQuestResolver_ApplyCompiledLabel::RunTest(const FString&)
{
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	auto* Graph = Fixture.Graph;
	auto* Root = Graph->QuestlineEdGraph.Get();
	const auto AddStep = [&](const TCHAR* Label)
	{
		auto* Step = NewObject<UQuestlineNode_Step>(Root, NAME_None, RF_Transactional);
		Root->AddNode(Step);
		Step->PostPlacedNewNode();
		Step->AllocateDefaultPins();
		Step->QuestGuid = FGuid::NewGuid();
		Step->NodeLabel = FText::FromString(Label);
		Step->ObjectiveClass = UCountingQuestObjective::StaticClass();
		return Step;
	};
	auto* Edited = AddStep(TEXT("Before"));
	auto* Owner = AddStep(TEXT("Taken"));
	const auto SetInDetails = [](UQuestlineNode_Step& Step, const TCHAR* Label)
	{
		auto* Property = FindFProperty<FProperty>(Step.GetClass(), GET_MEMBER_NAME_CHECKED(UQuestlineNode_ContentBase, NodeLabel));
		Step.PreEditChange(Property);
		Step.NodeLabel = FText::FromString(Label);
		FPropertyChangedEvent Change(Property, EPropertyChangeType::ValueSet);
		Step.PostEditChangeProperty(Change);
	};
	SetInDetails(*Edited, TEXT("Current"));
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Graph)) return false;
	SetInDetails(*Owner, TEXT("Free"));

	const FString Key = Edited->QuestGuid.ToString(EGuidFormats::Digits);
	const auto ApplyLabel = [&](const TCHAR* Label)
	{
		FQuestDataBundle Bundle;
		auto& Content = Bundle.TablesByType.Add(TEXT("content"));
		AddRow(Content, *Key, {{TEXT("graph"), TEXT("root")}, {TEXT("class"), TEXT("QuestlineNode_Step")}, {TEXT("NodeLabel"), Label}});
		const TMap<FString, const FQuestDataRow*> Rows{{Key, &Content.Rows[0]}};
		FQuestInPlacePlan Plan;
		PlanQuestInPlace(*Graph, Bundle, Rows, {}, Plan);
		FQuestApplyResult Result;
		ApplyQuestPlan(*Graph, Plan, Bundle, Rows, Result, {});
		return Result;
	};
	const auto Refused = ApplyLabel(TEXT("Taken"));
	TestTrue(TEXT("The compiled owner blocks Apply before it mutates the original"), Refused.bRefused && !Refused.ChangedAnything());
	TestEqual(TEXT("Refusing a label keeps the current value from Details"), Edited->NodeLabel.ToString(), FString(TEXT("Current")));
	{
		const FScopedTransaction Transaction(NSLOCTEXT("QuestResolverTests", "ApplyNewLabel", "Apply New Node Label"));
		const auto Applied = ApplyLabel(TEXT("Available"));
		TestTrue(TEXT("A free label still applies"), !Applied.bRefused && Applied.PropertiesWritten == 1);
	}
	TestEqual(TEXT("A free label reaches the live node"), Edited->NodeLabel.ToString(), FString(TEXT("Available")));
	GEditor->UndoTransaction();
	TestEqual(TEXT("Undo returns to the value from Details"), Edited->NodeLabel.ToString(), FString(TEXT("Current")));
	GEditor->RedoTransaction();
	return TestEqual(TEXT("Redo restores the applied value"), Edited->NodeLabel.ToString(), FString(TEXT("Available")));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_ApplyRejectsTwoKeysForNode, "SimpleQuest.Resolver.Apply.RejectsTwoKeysForNode", TestFlags)
bool FQuestResolver_ApplyRejectsTwoKeysForNode::RunTest(const FString&)
{
	auto* Graph = MakeTestQuestlineGraph();
	auto* Root = Graph->QuestlineEdGraph.Get();
	auto* Step = NewObject<UQuestlineNode_Step>(Root, NAME_None, RF_Transactional);
	Root->AddNode(Step);
	Step->PostPlacedNewNode();
	Step->AllocateDefaultPins();
	Step->QuestGuid = FGuid::NewGuid();
	Step->NodeLabel = FText::FromString(TEXT("Original"));
	Step->ImportSourceKey = TEXT("kill_boss");
	const FString Guid = Step->QuestGuid.ToString(EGuidFormats::Digits);
	for (bool bGuidFirst : {false, true})
	{
		FQuestDataBundle Bundle;
		auto& Content = Bundle.TablesByType.Add(TEXT("content"));
		AddRow(Content, bGuidFirst ? *Guid : TEXT("kill_boss"),
			{{TEXT("class"), TEXT("QuestlineNode_Step")}, {TEXT("NodeLabel"), TEXT("First")}});
		AddRow(Content, bGuidFirst ? TEXT("kill_boss") : *Guid,
			{{TEXT("class"), TEXT("QuestlineNode_Step")}, {TEXT("NodeLabel"), TEXT("Second")}});
		TMap<FString, const FQuestDataRow*> Rows;
		for (const auto& Row : Content.Rows) Rows.Add(Row.Key, &Row);
		FQuestInPlacePlan Plan;
		PlanQuestInPlace(*Graph, Bundle, Rows, {}, Plan);
		FQuestApplyResult Result;
		ApplyQuestPlan(*Graph, Plan, Bundle, Rows, Result);
		TestTrue(TEXT("Two spellings of one node are refused in either row order"), Result.bRefused && !Result.ChangedAnything());
	}
	return TestEqual(TEXT("Neither competing row changes the actual node"), Step->NodeLabel.ToString(), FString(TEXT("Original")));
}

class FQuestResolver_ValidateMoveDestination : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestResolver_ValidateMoveDestination::RunVariant(const FString& Scenario)
{
	auto* Graph = MakeTestQuestlineGraph();
	auto* Root = Graph->QuestlineEdGraph.Get();
	const auto Place = [&](UQuestlineNodeBase* Node)
	{
		Root->AddNode(Node);
		Node->PostPlacedNewNode();
		Node->AllocateDefaultPins();
		return Node;
	};
	const auto Key = [](const UQuestlineNodeBase* Node) { return Node->QuestGuid.ToString(EGuidFormats::Digits); };
	TArray<UQuestlineNode_Entry*> Entries;
	Root->GetNodesOfClass(Entries);
	if (Entries.Num() != 1) return false;
	auto* Step = Place(NewObject<UQuestlineNode_Step>(Root, NAME_None, RF_Transactional));
	auto* Output = Entries[0]->FindPinChecked(TEXT("Entered"));
	auto* Input = Step->FindPinChecked(TEXT("Activate"));
	if (!Root->GetSchema()->TryCreateConnection(Output, Input)) return false;

	const bool bCreate = Scenario == TEXT("CreatedDestination");
	const bool bOrphan = Scenario == TEXT("OrphanDestination");
	FString Destination = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	FQuestDataBundle Bundle;
	FQuestDataTable& Content = Bundle.TablesByType.Add(TEXT("content"));
	AddRow(Content, *Key(Entries[0]), {{TEXT("graph"), TEXT("root")}, {TEXT("class"), TEXT("QuestlineNode_Entry")}});
	if (bCreate)
	{
		AddRow(Content, *Destination, {{TEXT("graph"), TEXT("root")}, {TEXT("class"), TEXT("QuestlineNode_Quest")}});
	}
	else if (bOrphan)
	{
		Destination = Key(Place(NewObject<UQuestlineNode_Quest>(Root, NAME_None, RF_Transactional)));
	}
	else
	{
		Destination = Key(Place(NewObject<UQuestlineNode_Step>(Root, NAME_None, RF_Transactional)));
		AddRow(Content, *Destination, {{TEXT("graph"), TEXT("root")}, {TEXT("class"), TEXT("QuestlineNode_Step")}});
	}
	AddRow(Content, *Key(Step), {{TEXT("graph"), *Destination}, {TEXT("class"), TEXT("QuestlineNode_Step")}});
	TMap<FString, const FQuestDataRow*> Rows;
	for (const FQuestDataRow& Row : Content.Rows) Rows.Add(Row.Key, &Row);
	FQuestInPlacePlan Plan;
	PlanQuestInPlace(*Graph, Bundle, Rows, {}, Plan);
	FQuestApplyResult Applied;
	{
		const FScopedTransaction Transaction(NSLOCTEXT("QuestResolverTests", "ValidateMoveDestination", "Test Quest Move"));
		FQuestApplyOptions Options;
		Options.bDeleteOrphanedNodes = bOrphan;
		ApplyQuestPlan(*Graph, Plan, Bundle, Rows, Applied, Options);
	}
	if (!bCreate)
	{
		return TestTrue(TEXT("A move to an invalid final level refuses the entire plan"), Applied.bRefused && !Applied.ChangedAnything())
			&& TestTrue(TEXT("The live node and its original wire survive"), Root->Nodes.Contains(Step) && Output->LinkedTo.Contains(Input));
	}
	TArray<UQuestlineNode_Quest*> Containers;
	Root->GetNodesOfClass(Containers);
	if (!TestTrue(TEXT("The created destination owns the moved node"), !Applied.bRefused && Containers.Num() == 1
		&& Containers[0]->GetInnerGraph()->Nodes.Contains(Step))) return false;
	if (!TestTrue(TEXT("Undo restores the node and its wire"), GEditor->UndoTransaction() && Root->Nodes.Contains(Step)
		&& Output->LinkedTo.Contains(Input))) return false;
	return TestTrue(TEXT("Redo restores the reachable destination and move"), GEditor->RedoTransaction() && Root->Nodes.Contains(Containers[0])
		&& Containers[0]->GetInnerGraph()->Nodes.Contains(Step));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_ValidateMoveDestination_CreatedDestination, FQuestResolver_ValidateMoveDestination, "SimpleQuest.Resolver.Apply.ValidateMoveDestination.CreatedDestination", TestFlags)
bool FQuestResolver_ValidateMoveDestination_CreatedDestination::RunTest(const FString&)
{
	return RunVariant(TEXT("CreatedDestination"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_ValidateMoveDestination_NonContainer, FQuestResolver_ValidateMoveDestination, "SimpleQuest.Resolver.Apply.ValidateMoveDestination.NonContainer", TestFlags)
bool FQuestResolver_ValidateMoveDestination_NonContainer::RunTest(const FString&)
{
	return RunVariant(TEXT("NonContainer"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResolver_ValidateMoveDestination_OrphanDestination, FQuestResolver_ValidateMoveDestination, "SimpleQuest.Resolver.Apply.ValidateMoveDestination.OrphanDestination", TestFlags)
bool FQuestResolver_ValidateMoveDestination_OrphanDestination::RunTest(const FString&)
{
	return RunVariant(TEXT("OrphanDestination"));
}

namespace QuestTestFixtures
{
struct FRowWrite
{
	TStrongObjectPtr<UDataTable> Table{NewObject<UDataTable>(GetTransientPackage(), NAME_None, RF_Transactional)};
	FQuestDataBundle Source;
	UQuestImportMapping* Mapping = MakeMapping();
	FQuestInPlacePlan Plan;
	FQuestApplyResult Result;

	explicit FRowWrite(int32 InitialAmount = 7)
	{
		Table->RowStruct = FQuestResolverTestRow::StaticStruct();
		FQuestResolverTestRow Boss;
		Boss.type = TEXT("step");
		Boss.label = TEXT("Slay the boss");
		Boss.amount = InitialAmount;
		Table->AddRow(TEXT("kill_boss"), Boss);
		AddRow(Content(), TEXT("kill_boss"), {{TEXT("type"), TEXT("step")}, {TEXT("label"), TEXT("Kill the boss")}});
	}

	FQuestDataTable& Content() { return Source.TablesByType.FindOrAdd(TEXT("content")); }
	void Prepare() { PlanQuestRowsIntoTable(Source, *Table, *Mapping, Plan); }
	void Apply() { ApplyQuestRowPlan(*Table, Plan, Result); }
	void Write() { Prepare(); Apply(); }
	const FQuestResolverTestRow* Find(FName Id = TEXT("kill_boss")) const
	{
		return Table->FindRow<FQuestResolverTestRow>(Id, TEXT("Row check"), false);
	}
};
}

// T04. Exercise the editor's first public notification, including re-entrant edits.
class FQuestRowPublication : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Mode);
};

bool FQuestRowPublication::RunVariant(const FString& Mode)
{
	QuestTestFixtures::FRowWrite Rows;
	const FName B(TEXT("kill_boss"));
	FQuestResolverTestRow Preserve;
	Preserve.amount = 31;
	Rows.Table->AddRow(TEXT("extra"), Preserve);
	FDataTableRowHandle Ref;
	Ref.DataTable = Rows.Table.Get();
	Ref.RowName = B;
	const bool UpdateOnly = Mode == TEXT("UpdateOnly");
	if (!UpdateOnly)
	{
		AddRow(Rows.Content(), TEXT("added"), {{TEXT("type"), TEXT("step")}, {TEXT("label"), TEXT("new")}});
		AddRow(Rows.Content(), TEXT("last"), {{TEXT("type"), TEXT("step")}, {TEXT("label"), TEXT("last")}});
	}
	Rows.Prepare();
	const auto Original = Rows.Table->GetRowNames();
	TestEqual(TEXT("No preview write"), Original.Num(), 2);
	TestEqual(TEXT("No preview change"), Rows.Find()->label, FString(TEXT("Slay the boss")));
	const bool Conflict = Mode == TEXT("Conflict") || Mode == TEXT("Field");
	if (Mode == TEXT("Conflict")) Rows.Table->FindRow<FQuestResolverTestRow>(B,TEXT("edit"))->label = TEXT("manual");
	if (Mode == TEXT("Field"))
	{
		if (!Rows.Plan.Entries[0].Changes.Num()) return false;
		Rows.Plan.Entries[0].Changes[0].Property = TEXT("missingField");
	}
	int32 Notices = 0;
	const auto Handle = Rows.Table->OnDataTableChanged().AddLambda([&]
	{
		if (++Notices != 1) return;
		auto* Changed = Rows.Table->FindRow<FQuestResolverTestRow>(B,TEXT("handler"),false);
		TestTrue(TEXT("First notification sees full plan"), (UpdateOnly || (Rows.Find(TEXT("added")) && Rows.Find(TEXT("last")))) &&
			Changed && Changed->label == TEXT("Kill the boss"));
		if ((Mode == TEXT("Edit") || UpdateOnly) && Changed) Changed->amount = 8;
		if (Mode == TEXT("Delete")) Rows.Table->RemoveRow(B);
	});
	{
		TGuardValue<const UDataTable*> Watch(FQuestResolverTestRow::WatchImport, Rows.Table.Get());
		FScopedTransaction Tx(INVTEXT("Apply reviewed row changes"));
		Rows.Apply();
	}
	Rows.Table->OnDataTableChanged().Remove(Handle);
	TestEqual(TEXT("Expected refusal"), Rows.Result.bRefused, Conflict);
	if (Conflict)
	{
		TestEqual(TEXT("No notice"), Notices, 0);
		TestEqual(TEXT("Plan unchanged"), Rows.Table->GetRowNames(), Original);
		TestEqual(TEXT("Original/manual label survives"), Rows.Find()->label, FString(Mode == TEXT("Conflict") ? TEXT("manual") : TEXT("Slay the boss")));
		return !HasAnyErrors();
	}
	TestTrue(TEXT("Delivered change"), Notices > 0);
	if (Mode == TEXT("Delete")) return TestNull(TEXT("No resurrection"), Rows.Find()) && !HasAnyErrors();
	if (!Rows.Find() || (!UpdateOnly && !Rows.Find(TEXT("added"))) || !Rows.Find(TEXT("extra"))) return false;
	TestTrue(TEXT("Row handle resolves after structure change"), Ref.GetRow<FQuestResolverTestRow>(TEXT("check")) == Rows.Find());
	TestEqual(TEXT("Neighbor preserved"), Rows.Find(TEXT("extra"))->amount, 31);
	if (!UpdateOnly) TestEqual(TEXT("Default"), Rows.Find(TEXT("added"))->amount, 0);
	TestEqual(TEXT("Handler edit wins"), Rows.Find()->amount, (Mode == TEXT("Edit") || UpdateOnly) ? 8 : 7);
	const auto Now = Rows.Table->GetRowNames();
	TestTrue(TEXT("Existing order"), Now.Num() == (UpdateOnly ? 2 : 4) && Now[0] == Original[0] && Now[1] == Original[1]);
	if (!GEditor || !TestTrue(TEXT("One undo"), GEditor->UndoTransaction())) return false;
	TestEqual(TEXT("Keys restored"), Rows.Table->GetRowNames(), Original);
	if (!Rows.Find()) return false;
	TestEqual(TEXT("Content restored"), Rows.Find()->label, FString(TEXT("Slay the boss")));
	if (!TestTrue(TEXT("One redo"), GEditor->RedoTransaction())) return false;
	TestEqual(TEXT("Order restored"), Rows.Table->GetRowNames(), Now);
	TestTrue(TEXT("Mixed update restored"), Rows.Find() && Rows.Find()->label == TEXT("Kill the boss"));
	return !HasAnyErrors();
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestRowPublication_Conflict, FQuestRowPublication, "SimpleQuest.Resolver.RowPublish.Conflict", TestFlags)
bool FQuestRowPublication_Conflict::RunTest(const FString&)
{
	return RunVariant(TEXT("Conflict"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestRowPublication_Delete, FQuestRowPublication, "SimpleQuest.Resolver.RowPublish.Delete", TestFlags)
bool FQuestRowPublication_Delete::RunTest(const FString&)
{
	return RunVariant(TEXT("Delete"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestRowPublication_Edit, FQuestRowPublication, "SimpleQuest.Resolver.RowPublish.Edit", TestFlags)
bool FQuestRowPublication_Edit::RunTest(const FString&)
{
	return RunVariant(TEXT("Edit"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestRowPublication_Field, FQuestRowPublication, "SimpleQuest.Resolver.RowPublish.Field", TestFlags)
bool FQuestRowPublication_Field::RunTest(const FString&)
{
	return RunVariant(TEXT("Field"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestRowPublication_Mixed, FQuestRowPublication, "SimpleQuest.Resolver.RowPublish.Mixed", TestFlags)
bool FQuestRowPublication_Mixed::RunTest(const FString&)
{
	return RunVariant(TEXT("Mixed"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestRowPublication_UpdateOnly, FQuestRowPublication, "SimpleQuest.Resolver.RowPublish.UpdateOnly", TestFlags)
bool FQuestRowPublication_UpdateOnly::RunTest(const FString&)
{
	return RunVariant(TEXT("UpdateOnly"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRowReviewTest, "SimpleQuest.Resolver.RowApplyReviewedValues", TestFlags)
bool FQuestRowReviewTest::RunTest(const FString&)
{
	enum class EEdit { Same, Target, Source, Case, Other };
	for (auto Edit : {EEdit::Same,EEdit::Target,EEdit::Source,EEdit::Case,EEdit::Other})
	{
		QuestTestFixtures::FRowWrite Rows;
		auto* Target = Rows.Table->FindRow<FQuestResolverTestRow>(TEXT("kill_boss"),TEXT("Author edit"));
		auto& Source = Rows.Content().Rows[0].Cells;
		Target->amount = 3;
		Source.Remove(TEXT("label"));
		Source.Add(TEXT("amount"),FQuestDataValue::MakeString(TEXT("5")));
		const auto Preview = [&]
		{
			FQuestInPlacePlan Plan;
			PlanQuestRowsIntoTable(Rows.Source,*Rows.Table,*Rows.Mapping,Plan);
			return Plan;
		};
		auto Reviewed = Preview();
		if (Edit == EEdit::Other) Target->label = TEXT("unrelated");
		if (Edit == EEdit::Target) Target->amount = 7;
		if (Edit == EEdit::Source) Source[TEXT("amount")].StringForm = TEXT("9");
		if (Edit == EEdit::Case) Source[TEXT("type")].StringForm = TEXT("Step");
		const auto Apply = [&]
		{
			const auto Current = Preview();
			if (!QuestExport_ConfirmReview(Reviewed, Current)) return false;
			FScopedTransaction Tx(INVTEXT("Apply reviewed data"));
			FQuestApplyResult Result;
			ApplyQuestRowPlan(*Rows.Table,Current,Result);
			return !Result.bRefused && Result.ChangedAnything();
		};
		const bool Conflict = Edit != EEdit::Same && Edit != EEdit::Other;
		const int32 Before = Target->amount;
		const FString Note = Target->label;
		TestEqual(TEXT("Only relevant changes require another review"),Apply(),!Conflict);
		if (Conflict)
		{
			TestEqual(TEXT("No stale writes"),Rows.Find()->amount,Before);
			TestTrue(TEXT("Updated plan is sufficient"),Apply());
		}
		TestTrue(TEXT("Only reviewed values applied"),Rows.Find()->amount == (Edit == EEdit::Source ? 9 : 5) && Rows.Find()->label == Note);
		if (Rows.Find()->amount != Before) TestTrue(TEXT("Undo returns to latest author value"),GEditor->UndoTransaction() && Rows.Find()->amount == Before);
	}
	QuestTestFixtures::FRowWrite Rows;
	PlanQuestRowsIntoTable(Rows.Source,*Rows.Table,*Rows.Mapping,Rows.Plan);
	auto* Target = Rows.Table->FindRow<FQuestResolverTestRow>(TEXT("kill_boss"),TEXT("Late edit"));
	Target->label = TEXT("concurrent");
	ApplyQuestRowPlan(*Rows.Table,Rows.Plan,Rows.Result);
	TestTrue(TEXT("Even a late edit is safe"),Rows.Result.bRefused && Rows.Find()->label == TEXT("concurrent"));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRemovedWire, "SimpleQuest.Resolver.RoundTrip.RemovedWire", TestFlags)
bool FQuestRemovedWire::RunTest(const FString&)
{
	for (const bool Last : {false,true})
	{
		QuestTestFixtures::FRowWrite Rows;
		AddKind(*Rows.Mapping,UQuestlineNode_Step::StaticClass(),{TEXT("step")});
		auto& Wire = Rows.Mapping->WireBindings.AddDefaulted_GetRef();
		Wire.SourceColumn = TEXT("label");
		Wire.EdgeVerb = TEXT("activates");
		const FString Initial = Last ? TEXT("dest") : TEXT("(dest,other)");
		auto* Target = Rows.Table->FindRow<FQuestResolverTestRow>(TEXT("kill_boss"),TEXT("Wire"));
		Target->label = Initial;
		FQuestResolverTestRow Extra;
		Extra.type = TEXT("step");
		Extra.amount = 9;
		Rows.Table->AddRow(TEXT("dest"),Extra);
		Rows.Table->AddRow(TEXT("other"),Extra);
		FQuestDataEndpoint Endpoint;
		Endpoint.Kind = EQuestEndpointKind::DataTable;
		Endpoint.Table = TSoftObjectPtr<UDataTable>(Rows.Table.Get());
		TArray<FString> Warnings;
		const auto Import = [&](TMap<FString, UEdGraphNode*>& ByKey)
		{
			FQuestDataBundle Input;
			FString Error;
			TMap<FString, const FQuestDataRow*> Nodes;
			TSet<FString> Keys, Consumed;
			if (!QuestImport_ReadAndValidate(Endpoint, Rows.Mapping, Input, Nodes, Keys, Warnings, Error))
			{
				AddError(Error);
				return static_cast<UQuestlineGraph*>(nullptr);
			}
			auto* Graph = MakeTestQuestlineGraph();
			ClearQuestGraphDefaults(Graph->QuestlineEdGraph);
			ImportQuestGraphLevel(Graph->QuestlineEdGraph, TEXT("root"), Input, Nodes, ByKey, Consumed, Warnings);
			if (!WireQuestEdges(Input, ByKey, Consumed, Warnings, Error)) AddError(Error);
			return Graph;
		};
		TMap<FString, UEdGraphNode*> ByKey;
		auto* Graph = Import(ByKey);
		auto* Step = ByKey.FindRef(TEXT("kill_boss"));
		auto* Dest = ByKey.FindRef(TEXT("dest"));
		if (!Graph || !Step || !Dest) return false;
		auto* Output = Step->FindPinChecked(TEXT("Any Outcome"));
		if (!TestEqual(TEXT("Imported real pins"), Output->LinkedTo.Num(), Last ? 1 : 2)) return false;
		Output->BreakLinkTo(Dest->FindPinChecked(TEXT("Activate")));

		FQuestExportRequest Request;
		Request.Graph = Graph;
		Request.Endpoint = Endpoint;
		Request.Mapping = Rows.Mapping;
		FQuestExportOutcome Out;
		if (!QuestExport_Run(Request, Out) || !Out.bPlanned) { AddError(Out.Error); return false; }
		Rows.Plan = MoveTemp(Out.RowPlan);
		{
			FScopedTransaction Transaction(INVTEXT("Remove outgoing wire"));
			ApplyQuestRowPlan(*Rows.Table,Rows.Plan,Rows.Result);
		}
		if (!TestTrue(TEXT("Removing an edge writes the mapped cell"),Rows.Result.ChangedAnything())) continue;
		const FString Expected = Last ? TEXT("") : TEXT("other");
		TestTrue(TEXT("Exactly one target removed"), Rows.Find()->label == Expected && Rows.Find()->amount == 7 && Rows.Find(TEXT("other"))->amount == 9);
		TestTrue(TEXT("Undo restores original wire"),GEditor->UndoTransaction() && Rows.Find()->label == Initial);
		TestTrue(TEXT("Redo confirms removal"),GEditor->RedoTransaction() && Rows.Find()->label == Expected);
		TMap<FString, UEdGraphNode*> Reloaded;
		if (!Import(Reloaded)) return false;
		auto* Restored = Reloaded.FindRef(TEXT("kill_boss"));
		if (!TestNotNull(TEXT("Reimported owner"), Restored)) return false;
		const auto& Links = Restored->FindPinChecked(TEXT("Any Outcome"))->LinkedTo;
		TestEqual(TEXT("Deleted edge stays absent"), Links.Num(), Last ? 0 : 1);
		if (!Last && Links.Num() == 1)
			TestTrue(TEXT("Other edge still executes"), Links[0]->GetOwningNode() == Reloaded.FindRef(TEXT("other")));
		FQuestExportOutcome Repeated;
		if (!QuestExport_Run(Request, Repeated) || !Repeated.bPlanned) { AddError(Repeated.Error); return false; }
		TestEqual(TEXT("Repeated export is empty"), Repeated.RowPlan.ChangedNodeCount(), 0);
	}
	return !HasAnyErrors();
}

namespace QuestTestFixtures
{
bool ReadRow(const FString& Field, const FString& Value, FQuestDataBundle& Bundle, bool Tsv = false)
{
	if (Tsv)
	{
		FTsvQuestDataFormat Reader;
		return Reader.ReadBundle({{TEXT("content.tsv"), TEXT("key\t") + Field + TEXT("\nprobe\t") + Value + TEXT("\n")}}, Bundle);
	}
	FJsonQuestDataFormat Reader;
	const FString Cell = Value.IsEmpty() ? FString() : TEXT("\"") + Field + TEXT("\":") + Value;
	const FString Input = TEXT("{\"tablesByType\":{\"content\":{\"columns\":[\"") + Field +
		TEXT("\"],\"rows\":[{\"key\":\"probe\",\"cells\":{") + Cell + TEXT("}}]}}}");
	return Reader.ReadBundle({{TEXT("questline.json"), Input}}, Bundle);
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestTypedSource, "SimpleQuest.Resolver.Read.TypedSource", TestFlags)
bool FQuestTypedSource::RunTest(const FString&)
{
	using QuestTestFixtures::ReadRow;
	auto* Mapping = MakeMapping();
	const auto Verify = [&](const FString& Field, const FString& Input, bool Tsv, bool Valid)
	{
		FQuestDataBundle Source;
		if (!TestTrue(TEXT("Adapter read ") + Input, ReadRow(Field,Input,Source,Tsv))) return;
		AddRow(Source.TablesByType.FindChecked(TEXT("content")), TEXT("valid"), {{TEXT("label"),TEXT("edited")}});
		for (bool Existing : {false,true})
		{
			UDataTable* Table = NewObject<UDataTable>();
			Table->RowStruct = FQuestTagRenameTestRow::StaticStruct();
			FQuestTagRenameTestRow Row;
			Row.amount = 3;
			Row.ReferencedTags.AddTag(FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved")));
			if (Existing) Table->AddRow(TEXT("probe"),Row);
			FQuestInPlacePlan Plan;
			PlanQuestRowsIntoTable(Source,*Table,*Mapping,Plan);
			FQuestApplyResult Result;
			ApplyQuestRowPlan(*Table,Plan,Result);
			const auto* Actual = Table->FindRow<FQuestTagRenameTestRow>(TEXT("probe"),TEXT("Typed"),false);
			if (Valid)
			{
				TestTrue(TEXT("Valid ") + Input, Actual && Result.ChangedAnything() &&
					(Field == TEXT("amount") ? Actual->amount == 82 : Actual->ReferencedTags.IsEmpty()));
			}
			else
			{
				TestTrue(TEXT("Addressed, atomic refusal for ") + Input, Result.bRefused && !Result.ChangedAnything() &&
					!Table->GetRowMap().Contains(TEXT("valid")) && (Existing ? Actual && Actual->amount == 3 && Actual->ReferencedTags.Num() == 1 : Actual == nullptr) &&
					Plan.Refusals.ContainsByPredicate([&](const FString& Why){return Why.Contains(TEXT("probe")) && Why.Contains(Field);}));
			}
		}
	};
	for (bool Tsv : {false,true})
	{
		Verify(TEXT("amount"), TEXT("82"), Tsv, true);
		Verify(TEXT("amount"), Tsv ? TEXT("82steps") : TEXT("\"82steps\""), Tsv, false);
		Verify(TEXT("amount"), TEXT("2.7"), Tsv, false);
		Verify(TEXT("amount"), TEXT("2147483648"), Tsv, false);
	}
	Verify(TEXT("ReferencedTags"),TEXT("[\"SimpleQuest.Outcome.Solved\",\"Unknown.Missing.Tag\"]"),false,false);
	Verify(TEXT("ReferencedTags"),TEXT("[true]"),false,false);
	Verify(TEXT("ReferencedTags"),TEXT("[]"),false,true);
	{
		const FString ID = TEXT("ChildAmount_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + ID));
		Fixture.Graph->SetQuestlineID(ID);
		FQuestDataBundle Data;
		auto& Content = Data.TablesByType.Add(TEXT("content"));
		AddRow(Content,TEXT("reward"),{{TEXT("class"),TEXT("QuestlineNode_Reward")},{TEXT("NodeLabel"),TEXT("Valid")}});
		const TMap<FString,const FQuestDataRow*> Nodes{{TEXT("reward"),&Content.Rows[0]}};
		auto& Children = Data.TablesByType.Add(TEXT("xp_reward"));
		AddRow(Children,TEXT("reward/Rewards[0]"),{{TEXT("class"),TEXT("XPReward")},{TEXT("Amount"),TEXT("82steps")}});
		const int32 Count = Fixture.Graph->QuestlineEdGraph->Nodes.Num();
		FQuestImportOutcome Out;
		PlanQuestInPlace(*Fixture.Graph, Data, Nodes, {}, Out.Plan);
		QuestImport_ApplyInPlace(*Fixture.Graph, Data, Nodes, Out);
		TestTrue(TEXT("Invalid child amount prevents parent creation"), !Out.bApplied && Fixture.Graph->QuestlineEdGraph->Nodes.Num() == Count &&
			Out.Plan.Refusals.ContainsByPredicate([](const FString& Why){return Why.Contains(TEXT("reward/Rewards[0]")) && Why.Contains(TEXT("Amount"));}));
	}
	for (bool Complete : {false,true})
	{
		FQuestDataBundle Data;
		if (!ReadRow(TEXT("NodeLabel"), Complete ? TEXT("{\"ns\":\"Demo\",\"key\":\"Id\",\"src\":\"A\"}") : TEXT("{\"ns\":\"Demo\",\"key\":\"Id\"}"),Data)) return false;
		const auto& Row = Data.TablesByType.FindChecked(TEXT("content")).Rows[0];
		FQuestNodePlanEntry Entry;
		FQuestInPlacePlan Plan;
		auto* Node = NewObject<UQuestlineNode_Step>();
		DiffQuestObjectAgainstRow(Node,Row,{},Entry,Plan);
		if (Complete)
		{
			TArray<FString> Skipped;
			ApplyQuestChangesToObject(Node, Row.Key, Entry.Changes, Skipped);
			TestTrue(TEXT("Localized identity retained"), Node->NodeLabel.ToString() == TEXT("A") && FTextInspector::GetNamespace(Node->NodeLabel).Get(FString()) == TEXT("Demo") && FTextInspector::GetKey(Node->NodeLabel).Get(FString()) == TEXT("Id"));
		}
		else TestTrue(TEXT("Text requires source"), !Plan.Refusals.IsEmpty() && Entry.Changes.IsEmpty());
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResetReference, "SimpleQuest.Resolver.Plan.ResetReference", TestFlags)
bool FQuestResetReference::RunTest(const FString&)
{
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/ResetReference_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	TArray<UQuestlineNode_Step*> Nodes;
	Fixture.Graph->QuestlineEdGraph->GetNodesOfClass(Nodes);
	if (Nodes.IsEmpty()) return false;
	auto* Step = Nodes[0];
	Fixture.Graph->SetQuestlineID(TEXT("Config_") + FGuid::NewGuid().ToString(EGuidFormats::Digits));
	Step->QuestGuid = FGuid::NewGuid();
	Step->SetFlags(RF_Transactional);
	const auto* Property = FindFProperty<FSoftObjectProperty>(Step->GetClass(), TEXT("ConfigAsset"));
	if (!Property) return false;
	auto* Slot = Property->ContainerPtrToValuePtr<FSoftObjectPtr>(Step);
	*Slot = FSoftObjectPath(TEXT("/Game/Sample.Sample"));
	FQuestDataRow Row;
	Row.Key = TEXT("Step");
	Row.Cells.Add(TEXT("ConfigAsset"), FQuestDataValue::MakeEmpty());
	FQuestAbsentPolicyResolver Policies;
	Policies.Default = EQuestAbsentFieldPolicy::Reset;
	auto Diff = [&]
	{
		FQuestNodePlanEntry Entry;
		FQuestInPlacePlan Plan;
		DiffQuestObjectAgainstRow(Step, Row, {}, Entry, Plan, Policies);
		TestTrue(TEXT("Reset is permitted"), Plan.Refusals.IsEmpty());
		return Entry.Changes;
	};
	for (const auto Policy : {EQuestAbsentFieldPolicy::Preserve,EQuestAbsentFieldPolicy::Reset,EQuestAbsentFieldPolicy::Require})
	for (const FString Value : {FString(),FString(TEXT("TSV")),FString(TEXT("null")),FString(TEXT("\"/Game/Other.Other\""))})
	{
		const bool Blank = Value.IsEmpty() || Value == TEXT("TSV");
		FQuestDataBundle Data;
		if (!QuestTestFixtures::ReadRow(TEXT("ConfigAsset"),Blank ? FString() : Value,Data,Value == TEXT("TSV"))) return false;
		const auto& Source = Data.TablesByType.FindChecked(TEXT("content")).Rows[0];
		FQuestAbsentPolicyResolver Rule;
		Rule.Default = Policy;
		FQuestNodePlanEntry Entry;
		FQuestInPlacePlan Plan;
		DiffQuestObjectAgainstRow(Step,Source,{},Entry,Plan,Rule);
		const bool Refuse = Blank && Policy == EQuestAbsentFieldPolicy::Require;
		TestEqual(TEXT("Only a required blank is refused"),!Plan.Refusals.IsEmpty(),Refuse);
		if (Blank && Policy != EQuestAbsentFieldPolicy::Reset)
		{
			TestTrue(TEXT("No mutation for absent cell"), Entry.Changes.IsEmpty());
			continue;
		}
		const auto Before = Slot->ToSoftObjectPath();
		const auto Expected = Blank || Value == TEXT("null") ? FSoftObjectPath() : FSoftObjectPath(TEXT("/Game/Other.Other"));
		if (!TestEqual(TEXT("External edit"),Entry.Changes.Num(),1)) continue;
		{
			FScopedTransaction Transaction(INVTEXT("Apply external config"));
			TArray<FString> Skip;
			ApplyQuestChangesToObject(Step,Source.Key,Entry.Changes,Skip);
		}
		FQuestNodePlanEntry Again;
		DiffQuestObjectAgainstRow(Step,Source,{},Again,Plan,Rule);
		TestTrue(TEXT("Expected reference and no second edit"), Slot->ToSoftObjectPath()==Expected && Again.Changes.IsEmpty());
		if (!Blank && Policy == EQuestAbsentFieldPolicy::Preserve)
		{
			FQuestlineGraphCompiler Compiler;
			if (!TestTrue(TEXT("Reference edit compiles"),Compiler.Compile(Fixture.Graph))) return false;
			bool Published = false;
			for (const auto& Pair : Fixture.Graph->GetCompiledNodes())
				if (auto* Compiled = Cast<UQuestStep>(Pair.Value.Get()); Compiled && Compiled->GetQuestGuid() == Step->QuestGuid)
					Published = Compiled->GetConfigAsset().ToSoftObjectPath() == Expected;
			TestTrue(TEXT("Compiled step has the reviewed reference"),Published);
		}
		TestTrue(TEXT("Undo external reference"), GEditor->UndoTransaction() && Slot->ToSoftObjectPath()==Before);
		TestTrue(TEXT("Redo external reference"), GEditor->RedoTransaction() && Slot->ToSoftObjectPath()==Expected);
		GEditor->UndoTransaction();
	}
	const auto Changes = Diff();
	if (!TestEqual(TEXT("One reset requested"), Changes.Num(), 1)) return false;
	const auto Previous = Slot->ToSoftObjectPath();
	{
		FScopedTransaction Transaction(INVTEXT("Reset staged config reference"));
		TArray<FString> Skipped;
		if (!TestTrue(TEXT("The planned clear can be applied"),
			ApplyQuestChangesToObject(Step, Row.Key, Changes, Skipped) == 1 && Skipped.IsEmpty())) return false;
	}
	if (!TestTrue(TEXT("Reference cleared and repeated plan empty"), Slot->IsNull() && Diff().IsEmpty())) return false;
	return TestTrue(TEXT("Undo restores the original reference"), GEditor->UndoTransaction() && Slot->ToSoftObjectPath() == Previous)
		&& TestTrue(TEXT("Redo restores the cleared value"), GEditor->RedoTransaction() && Slot->IsNull() && Diff().IsEmpty());
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestTypedPreviewContract, "SimpleQuest.Resolver.Plan.InvalidCell",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FQuestTypedPreviewContract::RunTest(const FString&)
{
	auto* Graph = NewObject<UQuestlineGraph>();
	Graph->SetQuestlineID(TEXT("Unchanged"));
	FQuestDataRow Row;
	Row.Key = TEXT("ExampleRow");
	FQuestDataValue Invalid;
	Invalid.Kind = EQuestDataValueKind::Text;
	Invalid.Text = FText::FromString(TEXT("localized"));
	Row.Cells.Add(TEXT("QuestlineID"), Invalid);
	FQuestNodePlanEntry Entry;
	FQuestInPlacePlan Plan;
	DiffQuestObjectAgainstRow(Graph, Row, TEXT(""), Entry, Plan);
	TestTrue(TEXT("Refusal names row and column"), Plan.Refusals.ContainsByPredicate([](const FString& Why)
	{
		return Why.Contains(TEXT("ExampleRow")) && Why.Contains(TEXT("QuestlineID"));
	}));
	// HQ-PLAN. Compare a creation and an update against the same schema.
	UDataTable* Table = NewObject<UDataTable>();
	Table->RowStruct = FQuestResolverTestRow::StaticStruct();
	FQuestDataBundle Bundle;
	auto& DataRow = Bundle.TablesByType.Add(TEXT("content")).Rows.AddDefaulted_GetRef();
	DataRow.Key = TEXT("ExampleRow");
	DataRow.Cells.Add(TEXT("amount")).Kind = EQuestDataValueKind::Bool;
	auto* Mapping = MakeMapping();
	for (bool Existing : {false, true})
	{
		if (Existing) Table->AddRow(TEXT("ExampleRow"), FQuestResolverTestRow{});
		FQuestInPlacePlan Rows;
		PlanQuestRowsIntoTable(Bundle, *Table, *Mapping, Rows);
		TestTrue(Existing ? TEXT("Reject incompatible update") : TEXT("Reject incompatible creation"),
			Rows.Refusals.ContainsByPredicate([](const FString& Reason) { return Reason.Contains(TEXT("amount")); }));
		FQuestApplyResult Applied;
		ApplyQuestRowPlan(*Table, Rows, Applied);
		TestTrue(TEXT("No partial row is published"), Applied.bRefused && !Applied.ChangedAnything()
			&& Table->GetRowMap().Num() == (Existing ? 1 : 0));
	}
	TestTrue(TEXT("No property changes proposed"), Entry.Changes.IsEmpty());
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_StructColumnIsStructural, "SimpleQuest.Resolver.Plan.StructColumnIsStructural", TestFlags)
bool FQuestResolver_StructColumnIsStructural::RunTest(const FString& Parameters)
{
	// A decomposed struct's row names its type in a "struct" cell, the way an object's row names its class in "class".
	// Both describe the row, not a property on it, so comparing the row against a live struct must not report the cell
	// as a column that matches nothing. Writing a row always skipped it; comparing one did not, and warned once per
	// struct row on every in-place plan. Any layout shows it, so the test uses this file's own row struct.
	FQuestResolverTestRow Live;
	FQuestDataRow Row;
	Row.Key = TEXT("Owner/Rewards[0]/Payload");
	Row.Cells.Add(TEXT("struct"), FQuestDataValue::MakeString(TEXT("QuestResolverTestRow")));

	FQuestNodePlanEntry Entry;
	FQuestInPlacePlan Plan;
	DiffQuestContainerAgainstRow(FQuestResolverTestRow::StaticStruct(), &Live, Row, FString(), Entry, Plan);

	TestEqual(TEXT("Unmatched-column warnings for a struct row's type cell"), Plan.Warnings.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_UnregisteredTagKeepsItsName, "SimpleQuest.Resolver.Restore.UnregisteredTagKeepsItsName", TestFlags)
bool FQuestResolver_UnregisteredTagKeepsItsName::RunTest(const FString& Parameters)
{
	// Loading an asset keeps a tag the project doesn't register, so the questline still names the tag its author picked.
	// An import has to keep it too, whichever format wrote it: TSV writes a tag as (TagName="..."), JSON as the bare name
	// and a container as an array of bare names. Only the TSV form kept the name; the JSON forms came back without it.
	const FName Unregistered(TEXT("SimpleQuest.Test.NeverRegistered"));
	if (!TestFalse(TEXT("The fixture's tag is registered"), FGameplayTag::RequestGameplayTag(Unregistered, false).IsValid()))
	{
		return false;
	}
	const FProperty* TagProp = FQuestResolverTestRow::StaticStruct()->FindPropertyByName(TEXT("outcome"));
	// Any reflected FGameplayTagContainer will do. This one is exported from the runtime module and has no other duties.
	const FProperty* ContainerProp = FGiveAvailabilityChange::StaticStruct()->FindPropertyByName(TEXT("NewlyEnabled"));
	if (!TestNotNull(TEXT("The test row's tag field"), TagProp) || !TestNotNull(TEXT("FGiveAvailabilityChange's tag container"), ContainerProp))
	{
		return false;
	}

	FQuestResolverTestRow FromJson;
	TestTrue(TEXT("The bare name is written"),
		RestoreQuestCell(TagProp, TagProp->ContainerPtrToValuePtr<void>(&FromJson), FQuestDataValue::MakeString(Unregistered.ToString())));
	TestEqual(TEXT("The tag a bare name writes"), FromJson.outcome.GetTagName(), Unregistered);

	FQuestResolverTestRow FromTsv;
	const FString TsvForm = FString::Printf(TEXT("(TagName=\"%s\")"), *Unregistered.ToString());
	RestoreQuestCell(TagProp, TagProp->ContainerPtrToValuePtr<void>(&FromTsv), FQuestDataValue::MakeString(TsvForm));
	TestEqual(TEXT("The tag the (TagName=...) form writes"), FromTsv.outcome.GetTagName(), Unregistered);

	// A registered tag beside the unregistered one, so a count of one shows the name dropped rather than the array skipped.
	FQuestDataValue JsonContainer;
	JsonContainer.Kind = EQuestDataValueKind::Array;
	JsonContainer.Elements.Add(FQuestDataValue::MakeString(TAG_Outcome_AnyOutcome.GetTag().ToString()));
	JsonContainer.Elements.Add(FQuestDataValue::MakeString(Unregistered.ToString()));
	FGiveAvailabilityChange Change;
	RestoreQuestCell(ContainerProp, ContainerProp->ContainerPtrToValuePtr<void>(&Change), JsonContainer);
	TestEqual(TEXT("Tags a JSON array of one registered and one unregistered name writes"), Change.NewlyEnabled.Num(), 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_PlanSaysWhatItSkipsOrKeeps, "SimpleQuest.Resolver.Plan.SaysWhatItSkipsOrKeeps", TestFlags)
bool FQuestResolver_PlanSaysWhatItSkipsOrKeeps::RunTest(const FString& Parameters)
{
	// A re-import plan compares each cell by writing it into a scratch copy of the live value. A cell that didn't read left
	// the copy as it was, so the plan showed no change and said nothing. It has to name a value it can't read and a tag the
	// project doesn't register, and plan the kept tag as the change it is. The first test checks the tag is unregistered.
	const FString Unregistered = TEXT("SimpleQuest.Test.NeverRegistered");
	FQuestResolverTestRow Live;
	FQuestDataRow Row;
	Row.Key = TEXT("NodeA");
	Row.Cells.Add(TEXT("outcome"), FQuestDataValue::MakeString(Unregistered));
	Row.Cells.Add(TEXT("amount"), FQuestDataValue::MakeString(TEXT("not a number")));

	FQuestNodePlanEntry Entry;
	FQuestInPlacePlan Plan;
	DiffQuestContainerAgainstRow(FQuestResolverTestRow::StaticStruct(), &Live, Row, FString(), Entry, Plan);

	TestEqual(TEXT("Changes planned for an unregistered tag and an unreadable number"), Entry.Changes.Num(), 1);
	TestEqual(TEXT("Warnings for an unregistered tag and an unreadable number"), Plan.Warnings.Num(), 2);
	TestTrue(TEXT("A warning names the unregistered tag"),
		Plan.Warnings.ContainsByPredicate([&Unregistered](const FString& Warning) { return Warning.Contains(Unregistered); }));
	TestTrue(TEXT("A warning names the unreadable column"),
		Plan.Warnings.ContainsByPredicate([](const FString& Warning) { return Warning.Contains(TEXT("'amount'")); }));

	// The control: a registered tag plans its change without a word, so the warning above isn't one every tag draws.
	FQuestDataRow RegisteredRow;
	RegisteredRow.Key = TEXT("NodeB");
	RegisteredRow.Cells.Add(TEXT("outcome"), FQuestDataValue::MakeString(TAG_Outcome_AnyOutcome.GetTag().ToString()));
	FQuestNodePlanEntry RegisteredEntry;
	FQuestInPlacePlan RegisteredPlan;
	DiffQuestContainerAgainstRow(FQuestResolverTestRow::StaticStruct(), &Live, RegisteredRow, FString(), RegisteredEntry, RegisteredPlan);
	TestEqual(TEXT("Changes planned for a registered tag"), RegisteredEntry.Changes.Num(), 1);
	TestEqual(TEXT("Warnings for a registered tag"), RegisteredPlan.Warnings.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolver_RestoreSaysWhatItSkipsOrKeeps, "SimpleQuest.Resolver.Restore.SaysWhatItSkipsOrKeeps", TestFlags)
bool FQuestResolver_RestoreSaysWhatItSkipsOrKeeps::RunTest(const FString& Parameters)
{
	// Creating a questline writes every row through RestoreQuestRowProperties, which used to ignore whether each cell
	// landed, so a round trip could report "0 warning(s)" over tags it had dropped. The row the plan test reads has to draw
	// the same two warnings here, while a plain string beside them lands without one.
	const FString Unregistered = TEXT("SimpleQuest.Test.NeverRegistered");
	FQuestResolverTestRow Live;
	FQuestDataRow Row;
	Row.Key = TEXT("NodeA");
	Row.Cells.Add(TEXT("outcome"), FQuestDataValue::MakeString(Unregistered));
	Row.Cells.Add(TEXT("amount"), FQuestDataValue::MakeString(TEXT("not a number")));
	Row.Cells.Add(TEXT("label"), FQuestDataValue::MakeString(TEXT("plain")));

	TArray<FString> Warnings;
	RestoreQuestRowProperties(FQuestResolverTestRow::StaticStruct(), &Live, Row, Warnings);

	TestEqual(TEXT("Warnings for an unregistered tag and an unreadable number"), Warnings.Num(), 2);
	TestTrue(TEXT("A warning names the unregistered tag"),
		Warnings.ContainsByPredicate([&Unregistered](const FString& Warning) { return Warning.Contains(Unregistered); }));
	TestTrue(TEXT("A warning names the unreadable column"),
		Warnings.ContainsByPredicate([](const FString& Warning) { return Warning.Contains(TEXT("'amount'")); }));
	TestEqual(TEXT("The plain string's value"), Live.label, FString(TEXT("plain")));

	// A tag container reports each unregistered tag it kept, and not the registered one beside it.
	const FProperty* ContainerProp = FGiveAvailabilityChange::StaticStruct()->FindPropertyByName(TEXT("NewlyEnabled"));
	if (!TestNotNull(TEXT("FGiveAvailabilityChange's tag container"), ContainerProp))
	{
		return false;
	}
	FQuestDataValue JsonContainer;
	JsonContainer.Kind = EQuestDataValueKind::Array;
	JsonContainer.Elements.Add(FQuestDataValue::MakeString(TAG_Outcome_AnyOutcome.GetTag().ToString()));
	JsonContainer.Elements.Add(FQuestDataValue::MakeString(Unregistered));
	FGiveAvailabilityChange Change;
	TArray<FString> ContainerWarnings;
	RestoreQuestCellForImport(ContainerProp, ContainerProp->ContainerPtrToValuePtr<void>(&Change), JsonContainer, TEXT("NodeC"),
		TEXT("NewlyEnabled"), ContainerWarnings);
	TestEqual(TEXT("Warnings for a container of one registered and one unregistered tag"), ContainerWarnings.Num(), 1);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS

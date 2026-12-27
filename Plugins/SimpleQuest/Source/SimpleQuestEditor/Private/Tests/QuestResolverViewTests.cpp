// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Engine/DataTable.h"
#include "Misc/AutomationTest.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteAnd.h"
#include "Nodes/QuestlineNode_Entry.h"
#include "Nodes/QuestlineNode_Quest.h"
#include "Nodes/QuestlineNode_Step.h"
#include "Quests/QuestlineGraph.h"
#include "Resolver/ISimpleQuestDataFormat.h"
#include "Resolver/QuestBundleTransforms.h"
#include "Resolver/QuestDataBundle.h"
#include "Resolver/QuestDataFormatRegistry.h"
#include "Resolver/QuestExportOperations.h"
#include "Resolver/QuestImportMapping.h"
#include "Resolver/QuestImportOperations.h"
#include "Resolver/QuestInPlaceApply.h"
#include "Resolver/QuestInPlacePlan.h"
#include "Resolver/QuestInPlacePlanner.h"
#include "Resolver/QuestMappingSource.h"
#include "Resolver/QuestRowApply.h"
#include "Resolver/QuestRowPlanner.h"
#include "Tests/QuestGraphFixture.h"
#include "Tests/QuestResolverTestRow.h"

// A SOURCE IS A VIEW OF THE QUESTLINE. A studio's table shows the questline through its own columns, and most tables leave
// things out: wires, which Quest a node sits inside, rewards. These tests pin the three things that make that safe. A
// re-import leaves alone whatever the source has no way to state. Whatever the source does have a column for, the Mapping
// can reach. And the plan says what is outside the view.

namespace QuestResolverViewTest
{
	using namespace QuestTestFixtures;

	constexpr EAutomationTestFlags Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/**
	 * A questline with two Steps at the top level, First wired to Second, and a Quest called Chapter that holds a Step
	 * called Inside. Each answers to the key a studio's table would use for it: first, second, chapter, and inside.
	 */
	struct FViewFixture
	{
		UQuestlineGraph* Graph = nullptr;
		UEdGraph* Root = nullptr;
		UQuestlineNode_Step* First = nullptr;
		UQuestlineNode_Step* Second = nullptr;
		UQuestlineNode_Quest* Chapter = nullptr;
		UQuestlineNode_Step* Inside = nullptr;

		FViewFixture()
		{
			Graph = NewObject<UQuestlineGraph>(GetTransientPackage());
			Graph->QuestlineEdGraph = NewObject<UEdGraph>(Graph, NAME_None, RF_Transactional);
			Graph->QuestlineEdGraph->Schema = UQuestlineGraphSchema::StaticClass();
			Graph->QuestlineEdGraph->GetSchema()->CreateDefaultNodesForGraph(*Graph->QuestlineEdGraph);
			Root = Graph->QuestlineEdGraph;

			First = Keyed(Place<UQuestlineNode_Step>(Root, TEXT("First")), TEXT("first"));
			Second = Keyed(Place<UQuestlineNode_Step>(Root, TEXT("Second")), TEXT("second"));
			Chapter = Keyed(Place<UQuestlineNode_Quest>(Root, TEXT("Chapter")), TEXT("chapter"));
			Inside = Keyed(Place<UQuestlineNode_Step>(Chapter->GetInnerGraph(), TEXT("Inside")), TEXT("inside"));
			Wire(First, Second);
		}

		template <typename TNode>
		static TNode* Keyed(TNode* Node, const TCHAR* Key)
		{
			if (!Node->QuestGuid.IsValid()) { Node->QuestGuid = FGuid::NewGuid(); }
			Node->ImportSourceKey = Key;
			return Node;
		}

		static bool IsWired(const UQuestlineNodeBase* From, const UQuestlineNodeBase* To)
		{
			return From->GetPinByRole(EQuestPinRole::AnyOutcomeOut)->LinkedTo.Contains(To->GetPinByRole(EQuestPinRole::ExecIn));
		}

		/** The node in Graph that was imported under Key, or null. */
		static UQuestlineNodeBase* FindByKey(const UEdGraph* InGraph, const TCHAR* Key)
		{
			for (UEdGraphNode* Node : InGraph->Nodes)
			{
				UQuestlineNodeBase* Quest = Cast<UQuestlineNodeBase>(Node);
				if (Quest && Quest->ImportSourceKey == Key) { return Quest; }
			}
			return nullptr;
		}
	};

	void MapKind(UQuestImportMapping& Mapping, TSubclassOf<UQuestlineNodeBase> Class, const TCHAR* Value)
	{
		FQuestDiscriminatorClass Kind;
		Kind.NodeClass = TSoftClassPtr<UQuestlineNodeBase>(Class);
		Kind.Values.Add(Value);
		Kind.PrimaryValue = Value;
		Mapping.DiscriminatorClasses.Add(MoveTemp(Kind));
	}

	/** A Mapping whose "type" column tells a Step ("objective") from a Quest ("chapter") from a Start node ("start"). */
	UQuestImportMapping* MakeViewMapping()
	{
		UQuestImportMapping* Mapping = NewObject<UQuestImportMapping>(GetTransientPackage());
		Mapping->DiscriminatorColumn = TEXT("type");
		MapKind(*Mapping, UQuestlineNode_Step::StaticClass(), TEXT("objective"));
		MapKind(*Mapping, UQuestlineNode_Quest::StaticClass(), TEXT("chapter"));
		MapKind(*Mapping, UQuestlineNode_Entry::StaticClass(), TEXT("start"));
		return Mapping;
	}

	void WireColumn(UQuestImportMapping& Mapping, const TCHAR* Column)
	{
		FQuestWireBinding Wire;
		Wire.SourceColumn = Column;   // "activates" from the node's main forward pin, which is what a "next" column means
		Mapping.WireBindings.Add(MoveTemp(Wire));
	}

	/** A studio's source as a format hands it over: one table of rows under the studio's keys, and the questline's own row. */
	struct FViewSource
	{
		FQuestDataBundle Bundle;
		TMap<FString, const FQuestDataRow*> NodeRowsByKey;
		TSet<FString> AllRowKeys;
		TArray<FString> Warnings;
		FString Error;

		FViewSource()
		{
			FQuestDataTable Self;
			FQuestDataRow SelfRow;
			SelfRow.Key = TEXT("QL_View");
			SelfRow.Cells.Add(TEXT("class"), FQuestDataValue::MakeString(TEXT("QuestlineGraph")));
			Self.Columns.Add(TEXT("class"));
			Self.Rows.Add(MoveTemp(SelfRow));
			Bundle.TablesByType.Add(TEXT("questline_graph"), MoveTemp(Self));
			Bundle.bSelfRowSynthesized = true;   // made up here, as reading a DataTable makes one up
			Bundle.TablesByType.Add(TEXT("content"), FQuestDataTable());
		}

		/** An empty value is a cell the source has and left blank. Leave a column out and the row has no such cell at all. */
		FViewSource& Row(const TCHAR* Key, std::initializer_list<TPair<const TCHAR*, const TCHAR*>> Cells)
		{
			FQuestDataTable& Content = Bundle.TablesByType[TEXT("content")];
			FQuestDataRow NewRow;
			NewRow.Key = Key;
			for (const TPair<const TCHAR*, const TCHAR*>& Cell : Cells)
			{
				const bool bBlank = FCString::Strlen(Cell.Value) == 0;
				NewRow.Cells.Add(Cell.Key, bBlank ? FQuestDataValue::MakeEmpty() : FQuestDataValue::MakeString(Cell.Value));
				Content.Columns.AddUnique(Cell.Key);
			}
			Content.Rows.Add(MoveTemp(NewRow));
			return *this;
		}

		/** What an import does once it has a bundle, then a plan against Target. Call it once, after the last Row. */
		bool Plan(const UQuestImportMapping* Mapping, const UQuestlineGraph* Target, FQuestInPlacePlan& OutPlan)
		{
			if (!QuestImport_ValidateBundle(Mapping, Target, Bundle, NodeRowsByKey, AllRowKeys, Warnings, Error)) { return false; }
			PlanQuestInPlace(*Target, Bundle, NodeRowsByKey, Warnings, OutPlan);
			return true;
		}

		void Apply(UQuestlineGraph* Target, const FQuestInPlacePlan& Plan, FQuestApplyResult& OutResult) const
		{
			ApplyQuestPlan(*Target, Plan, Bundle, NodeRowsByKey, OutResult, FQuestApplyOptions());
		}
	};

	const FQuestNodePlanEntry* EntryFor(const FQuestInPlacePlan& Plan, const TCHAR* Key)
	{
		return Plan.Entries.FindByPredicate([Key](const FQuestNodePlanEntry& Entry) { return Entry.Key == Key; });
	}

	bool AnyContains(const TArray<FString>& Lines, const FString& Text)
	{
		return Lines.ContainsByPredicate([&Text](const FString& Line) { return Line.Contains(Text); });
	}
}

// The defect this arc started from: a table with no wiring column unwired the whole questline on re-import, because every
// live wire the source did not carry was planned as a removal.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolverView_UnstatedWires, "SimpleQuest.Resolver.View.WiresTheSourceCannotStateSurviveAReimport", QuestResolverViewTest::Flags)
bool FQuestResolverView_UnstatedWires::RunTest(const FString& Parameters)
{
	using namespace QuestResolverViewTest;
	FViewFixture Fixture;
	const UQuestImportMapping* Mapping = MakeViewMapping();

	// A row for each Step, and nowhere to say what leads to what.
	{
		FViewSource Source;
		Source.Row(TEXT("first"), { { TEXT("type"), TEXT("objective") } }).Row(TEXT("second"), { { TEXT("type"), TEXT("objective") } });
		FQuestInPlacePlan Plan;
		if (!Source.Plan(Mapping, Fixture.Graph, Plan)) { AddError(Source.Error); return false; }
		TestEqual(TEXT("Wires planned for removal by a source with nowhere to state a wire"), Plan.RemovedEdges.Num(), 0);
		TestEqual(TEXT("Wires the plan says it left alone"), Plan.UnstatedEdgeCount, 1);
		TestEqual(TEXT("Refusals"), Plan.Refusals.Num(), 0);
	}

	// The same rows from a source that lists its connections, and lists none. Now the missing wire is a statement.
	{
		FViewSource Source;
		Source.Row(TEXT("first"), { { TEXT("type"), TEXT("objective") } }).Row(TEXT("second"), { { TEXT("type"), TEXT("objective") } });
		Source.Bundle.bHasEdgeTable = true;
		FQuestInPlacePlan Plan;
		if (!Source.Plan(Mapping, Fixture.Graph, Plan)) { AddError(Source.Error); return false; }
		TestEqual(TEXT("Wires planned for removal by a list of connections that leaves one out"), Plan.RemovedEdges.Num(), 1);
		TestEqual(TEXT("Wires left alone by a source that lists every connection"), Plan.UnstatedEdgeCount, 0);
	}

	// A list of connections speaks for the nodes it has rows for, and First has no row here.
	{
		FViewSource Source;
		Source.Row(TEXT("second"), { { TEXT("type"), TEXT("objective") } });
		Source.Bundle.bHasEdgeTable = true;
		FQuestInPlacePlan Plan;
		if (!Source.Plan(Mapping, Fixture.Graph, Plan)) { AddError(Source.Error); return false; }
		TestEqual(TEXT("Wires planned for removal that leave a node the source has no row for"), Plan.RemovedEdges.Num(), 0);
		TestEqual(TEXT("Wires left alone because the node they leave has no row"), Plan.UnstatedEdgeCount, 1);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolverView_WiringColumn, "SimpleQuest.Resolver.View.AWiringColumnSpeaksForItsPin", QuestResolverViewTest::Flags)
bool FQuestResolverView_WiringColumn::RunTest(const FString& Parameters)
{
	using namespace QuestResolverViewTest;
	FViewFixture Fixture;
	UQuestImportMapping* Mapping = MakeViewMapping();
	WireColumn(*Mapping, TEXT("next"));

	// The cell names the wire that is already there.
	{
		FViewSource Source;
		Source.Row(TEXT("first"), { { TEXT("type"), TEXT("objective") }, { TEXT("next"), TEXT("second") } })
		      .Row(TEXT("second"), { { TEXT("type"), TEXT("objective") } });
		FQuestInPlacePlan Plan;
		if (!Source.Plan(Mapping, Fixture.Graph, Plan)) { AddError(Source.Error); return false; }
		TestEqual(TEXT("Wires added when the cell names the wire already there"), Plan.AddedEdges.Num(), 0);
		TestEqual(TEXT("Wires removed when the cell names the wire already there"), Plan.RemovedEdges.Num(), 0);
		TestEqual(TEXT("Wires left alone when a column speaks for the only wire"), Plan.UnstatedEdgeCount, 0);
	}

	// The column exists, and First's row has no cell for it: the row says nothing about First's wire.
	{
		FViewSource Source;
		Source.Row(TEXT("first"), { { TEXT("type"), TEXT("objective") } })
		      .Row(TEXT("second"), { { TEXT("type"), TEXT("objective") }, { TEXT("next"), TEXT("") } });
		FQuestInPlacePlan Plan;
		if (!Source.Plan(Mapping, Fixture.Graph, Plan)) { AddError(Source.Error); return false; }
		TestEqual(TEXT("Wires removed from a row that has no cell in the wiring column"), Plan.RemovedEdges.Num(), 0);
		TestEqual(TEXT("Wires left alone on a row that has no cell in the wiring column"), Plan.UnstatedEdgeCount, 1);
	}

	// First's cell is there and blank: First leads nowhere.
	{
		FViewSource Source;
		Source.Row(TEXT("first"), { { TEXT("type"), TEXT("objective") }, { TEXT("next"), TEXT("") } })
		      .Row(TEXT("second"), { { TEXT("type"), TEXT("objective") } });
		FQuestInPlacePlan Plan;
		if (!Source.Plan(Mapping, Fixture.Graph, Plan)) { AddError(Source.Error); return false; }
		TestEqual(TEXT("Wires removed by a blank cell in the wiring column"), Plan.RemovedEdges.Num(), 1);

		FQuestApplyResult Result;
		Source.Apply(Fixture.Graph, Plan, Result);
		TestFalse(TEXT("First still leads to Second after its wiring cell was blanked"), FViewFixture::IsWired(Fixture.First, Fixture.Second));
	}
	return true;
}

// Logged as "an empty graph cell pulls nested nodes to the top level". A table with no nesting column gives every row an
// empty level, and the planner read that as a different level from the one the node was in.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolverView_NoLevel, "SimpleQuest.Resolver.View.ARowThatNamesNoLevelStaysWhereItIs", QuestResolverViewTest::Flags)
bool FQuestResolverView_NoLevel::RunTest(const FString& Parameters)
{
	using namespace QuestResolverViewTest;
	FViewFixture Fixture;
	const UQuestImportMapping* Mapping = MakeViewMapping();

	FViewSource Source;
	Source.Row(TEXT("inside"), { { TEXT("type"), TEXT("objective") } }).Row(TEXT("brand_new"), { { TEXT("type"), TEXT("objective") } });
	FQuestInPlacePlan Plan;
	if (!Source.Plan(Mapping, Fixture.Graph, Plan)) { AddError(Source.Error); return false; }
	TestEqual(TEXT("Refusals"), Plan.Refusals.Num(), 0);

	const FQuestNodePlanEntry* Inside = EntryFor(Plan, TEXT("inside"));
	const FQuestNodePlanEntry* BrandNew = EntryFor(Plan, TEXT("brand_new"));
	if (!TestNotNull(TEXT("A plan entry for the nested Step"), Inside) || !TestNotNull(TEXT("A plan entry for the new row"), BrandNew)) { return false; }
	TestFalse(TEXT("A nested Step whose row names no level is planned as a move"), Inside->bMoved);
	TestEqual(TEXT("The level a new row with no level is created in"), BrandNew->GraphCell, FString(TEXT("root")));

	FQuestApplyResult Result;
	Source.Apply(Fixture.Graph, Plan, Result);
	TestEqual(TEXT("Nodes moved by a source that names no level"), Result.NodesMoved, 0);
	TestTrue(TEXT("The nested Step is still inside its Quest"), Fixture.Chapter->GetInnerGraph()->Nodes.Contains(Fixture.Inside));
	TestNotNull(TEXT("The new row's node, at the top level"), FViewFixture::FindByKey(Fixture.Root, TEXT("brand_new")));

	// With no questline to compare against - a fresh import - the only place such a row can go is the top level.
	FViewSource Fresh;
	Fresh.Row(TEXT("inside"), { { TEXT("type"), TEXT("objective") } });
	if (!QuestImport_ValidateBundle(Mapping, nullptr, Fresh.Bundle, Fresh.NodeRowsByKey, Fresh.AllRowKeys, Fresh.Warnings, Fresh.Error))
	{
		AddError(Fresh.Error);
		return false;
	}
	TestEqual(TEXT("The level a fresh import gives a row that names none"), Fresh.NodeRowsByKey[TEXT("inside")]->Get(TEXT("graph")), FString(TEXT("root")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolverView_NestingColumnIn, "SimpleQuest.Resolver.View.TheNestingColumnPlacesARow", QuestResolverViewTest::Flags)
bool FQuestResolverView_NestingColumnIn::RunTest(const FString& Parameters)
{
	using namespace QuestResolverViewTest;
	FViewFixture Fixture;
	UQuestImportMapping* Mapping = MakeViewMapping();
	Mapping->NestingColumn = TEXT("parent");

	// Second goes into the Quest, Inside comes out to the top level, and First's blank cell leaves it where it is.
	FViewSource Source;
	Source.Row(TEXT("first"), { { TEXT("type"), TEXT("objective") }, { TEXT("parent"), TEXT("") } })
	      .Row(TEXT("second"), { { TEXT("type"), TEXT("objective") }, { TEXT("parent"), TEXT("chapter") } })
	      .Row(TEXT("chapter"), { { TEXT("type"), TEXT("chapter") }, { TEXT("parent"), TEXT("") } })
	      .Row(TEXT("inside"), { { TEXT("type"), TEXT("objective") }, { TEXT("parent"), TEXT("root") } });
	FQuestInPlacePlan Plan;
	if (!Source.Plan(Mapping, Fixture.Graph, Plan)) { AddError(Source.Error); return false; }
	TestEqual(TEXT("Refusals"), Plan.Refusals.Num(), 0);

	const FQuestNodePlanEntry* First = EntryFor(Plan, TEXT("first"));
	const FQuestNodePlanEntry* Second = EntryFor(Plan, TEXT("second"));
	const FQuestNodePlanEntry* Inside = EntryFor(Plan, TEXT("inside"));
	if (!First || !Second || !Inside) { AddError(TEXT("The plan has no entry for one of the three Steps")); return false; }
	TestFalse(TEXT("A row with a blank nesting cell is planned as a move"), First->bMoved);
	TestTrue(TEXT("A row whose nesting cell names a Quest is planned as a move"), Second->bMoved);
	TestTrue(TEXT("A row whose nesting cell says root is planned as a move"), Inside->bMoved);

	// First leads to Second, and Second is leaving First's graph. No column speaks for that wire, and it still has to go.
	TestEqual(TEXT("Wires removed because a move would leave them joining two graphs"), Plan.RemovedEdges.Num(), 1);

	FQuestApplyResult Result;
	Source.Apply(Fixture.Graph, Plan, Result);
	TestEqual(TEXT("Nodes moved"), Result.NodesMoved, 2);
	TestTrue(TEXT("Second is inside the Quest"), Fixture.Chapter->GetInnerGraph()->Nodes.Contains(Fixture.Second));
	TestTrue(TEXT("Inside is at the top level"), Fixture.Root->Nodes.Contains(Fixture.Inside));
	TestTrue(TEXT("First is still at the top level"), Fixture.Root->Nodes.Contains(Fixture.First));
	TestFalse(TEXT("First still leads to a Step that moved into another graph"), FViewFixture::IsWired(Fixture.First, Fixture.Second));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolverView_NestingColumnOut, "SimpleQuest.Resolver.View.TheNestingColumnIsWrittenOnExport", QuestResolverViewTest::Flags)
bool FQuestResolverView_NestingColumnOut::RunTest(const FString& Parameters)
{
	using namespace QuestResolverViewTest;
	UQuestImportMapping* Mapping = MakeViewMapping();
	Mapping->NestingColumn = TEXT("parent");

	const FString ChapterGuid = TEXT("4D88DDB0450CAE0BE0549F9F56892550");
	const FString StepGuid    = TEXT("643F4B0946C4741C952AACB8AC82550B");

	// What export builds before the Mapping restates it: our keys, our class names, and a level named by our key.
	FQuestDataBundle Bundle;
	FQuestDataTable Content;
	auto AddOurRow = [&Content](const FString& Key, const FString& Level, const TCHAR* Class)
	{
		FQuestDataRow Row;
		Row.Key = Key;
		Row.Cells.Add(TEXT("graph"), FQuestDataValue::MakeString(Level));
		Row.Cells.Add(TEXT("class"), FQuestDataValue::MakeString(Class));
		Content.Rows.Add(MoveTemp(Row));
	};
	AddOurRow(ChapterGuid, TEXT("root"), TEXT("QuestlineNode_Quest"));
	AddOurRow(StepGuid, ChapterGuid, TEXT("QuestlineNode_Step"));
	Bundle.TablesByType.Add(TEXT("content"), MoveTemp(Content));

	TMap<FString, FString> SourceKeyByGuid;
	SourceKeyByGuid.Add(ChapterGuid, TEXT("chapter_1"));
	SourceKeyByGuid.Add(StepGuid, TEXT("c1_step"));

	TArray<FString> Warnings;
	QuestBundle_ApplyReverseMapping(Bundle, *Mapping, SourceKeyByGuid, {}, Warnings);

	const FQuestDataTable& Restated = Bundle.TablesByType[TEXT("content")];
	const FQuestDataRow* Chapter = Restated.Rows.FindByPredicate([](const FQuestDataRow& Row) { return Row.Key == TEXT("chapter_1"); });
	const FQuestDataRow* Step    = Restated.Rows.FindByPredicate([](const FQuestDataRow& Row) { return Row.Key == TEXT("c1_step"); });
	if (!Chapter || !Step) { AddError(TEXT("The export has no row under one of the studio's keys")); return false; }

	TestEqual(TEXT("The nesting cell of a Step inside a Quest"), Step->Get(TEXT("parent")), FString(TEXT("chapter_1")));
	TestEqual(TEXT("The nesting cell of a node at the top level"), Chapter->Get(TEXT("parent")), FString(TEXT("root")));
	TestFalse(TEXT("A row written through a nesting column also carries our own level cell"), Step->Cells.Contains(TEXT("graph")));
	TestTrue(TEXT("The export has the nesting column"), Restated.Columns.Contains(TEXT("parent")));
	TestFalse(TEXT("The export has a column for our own level cell"), Restated.Columns.Contains(TEXT("graph")));
	return true;
}

// The whole premise in one test: write the questline into a studio's table, read the table back, and nothing changes -
// with a table that shows nesting and wiring, and with one that shows neither.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolverView_RoundTrip, "SimpleQuest.Resolver.View.ARoundTripThroughATableLeavesTheQuestlineAlone", QuestResolverViewTest::Flags)
bool FQuestResolverView_RoundTrip::RunTest(const FString& Parameters)
{
	using namespace QuestResolverViewTest;
	FViewFixture Fixture;

	int32 NodesInsideTheQuest = 0;
	for (const UEdGraphNode* Node : Fixture.Chapter->GetInnerGraph()->Nodes)
	{
		const UQuestlineNodeBase* Quest = Cast<UQuestlineNodeBase>(Node);
		if (Quest && !Quest->IsPassThroughNode()) { ++NodesInsideTheQuest; }
	}

	for (const bool bShowsNestingAndWiring : { true, false })
	{
		const TCHAR* Which = bShowsNestingAndWiring ? TEXT("with nesting and wiring columns") : TEXT("with neither column");

		UQuestImportMapping* Mapping = MakeViewMapping();
		FQuestColumnBinding Label;
		Label.SourceColumn = TEXT("label");
		Label.TargetProperty = TEXT("NodeLabel");
		Mapping->Bindings.Add(Label);
		if (bShowsNestingAndWiring)
		{
			Mapping->NestingColumn = TEXT("parent");
			WireColumn(*Mapping, TEXT("next"));
		}

		UDataTable* Table = NewObject<UDataTable>(GetTransientPackage(),
			bShowsNestingAndWiring ? TEXT("DT_ViewRoundTripFull") : TEXT("DT_ViewRoundTripNarrow"), RF_Transactional);
		Table->RowStruct = FQuestResolverViewRow::StaticStruct();
		Table->AddToRoot();

		FQuestExportRequest Export;
		Export.Graph = Fixture.Graph;
		Export.Endpoint.Kind = EQuestEndpointKind::DataTable;
		Export.Endpoint.Table = TSoftObjectPtr<UDataTable>(Table);
		Export.Mapping = Mapping;

		FQuestExportOutcome Exported;
		if (!QuestExport_Run(Export, Exported)) { AddError(Exported.Error); Table->RemoveFromRoot(); return false; }
		TestEqual(*FString::Printf(TEXT("Refusals exporting into a table %s"), Which), Exported.RowPlan.Refusals.Num(), 0);

		// What the plan says is outside the view. One wire and the Quest's contents, and only when no column shows them.
		const FString NestingLine = FString::Printf(TEXT("%d node(s) sit inside a Quest"), NodesInsideTheQuest);
		TestEqual(*FString::Printf(TEXT("The plan reports one wire as not written, %s"), Which),
			AnyContains(Exported.RowPlan.Warnings, TEXT("1 wire(s)")), !bShowsNestingAndWiring);
		TestEqual(*FString::Printf(TEXT("The plan reports the Quest's contents as not placed, %s"), Which),
			AnyContains(Exported.RowPlan.Warnings, NestingLine), !bShowsNestingAndWiring);
		TestFalse(*FString::Printf(TEXT("The plan calls anything lost, %s"), Which), AnyContains(Exported.RowPlan.Warnings, TEXT("lost")));

		TMap<FString, const FQuestDataRow*> RowsByKey;
		for (const FQuestDataRow& Row : Exported.PlannedBundle.TablesByType[TEXT("content")].Rows) { RowsByKey.Add(Row.Key, &Row); }
		FQuestApplyResult Written;
		ApplyQuestRowPlan(*Table, Exported.RowPlan, RowsByKey, Written);

		const FQuestResolverViewRow* FirstRow  = Table->FindRow<FQuestResolverViewRow>(TEXT("first"), TEXT("test"), false);
		const FQuestResolverViewRow* InsideRow = Table->FindRow<FQuestResolverViewRow>(TEXT("inside"), TEXT("test"), false);
		if (!FirstRow || !InsideRow) { AddError(TEXT("The table has no row for one of the Steps")); Table->RemoveFromRoot(); return false; }
		TestEqual(*FString::Printf(TEXT("First's label in the table, %s"), Which), FirstRow->label, FString(TEXT("First")));
		TestEqual(*FString::Printf(TEXT("Inside's nesting field, %s"), Which), InsideRow->parent,
			bShowsNestingAndWiring ? FName(TEXT("chapter")) : FName());
		TestEqual(*FString::Printf(TEXT("First's nesting field, %s"), Which), FirstRow->parent,
			bShowsNestingAndWiring ? FName(TEXT("root")) : FName());
		TestEqual(*FString::Printf(TEXT("First's wiring field, %s"), Which), FirstRow->next,
			bShowsNestingAndWiring ? FString(TEXT("second")) : FString());

		// Back in from the table just written.
		FQuestImportRequest Import;
		Import.Endpoint = Export.Endpoint;
		Import.Mapping = Mapping;
		Import.Policies = QuestImport_ResolvePolicies(Mapping, /*bResetAbsent*/ false);

		FQuestImportOutcome Planned;
		if (!QuestImport_RunInPlace(*Fixture.Graph, Import, /*bApply*/ false, Planned)) { AddError(Planned.Error); Table->RemoveFromRoot(); return false; }

		const FQuestInPlacePlan& Plan = Planned.Plan;
		TestEqual(*FString::Printf(TEXT("Refusals re-importing a table %s"), Which), Plan.Refusals.Num(), 0);
		TestEqual(*FString::Printf(TEXT("Nodes created re-importing a table %s"), Which), Plan.CountOf(EQuestNodePlanAction::Create), 0);
		TestEqual(*FString::Printf(TEXT("Nodes orphaned re-importing a table %s"), Which), Plan.CountOf(EQuestNodePlanAction::Orphan), 0);
		TestEqual(*FString::Printf(TEXT("Nodes changed re-importing a table %s"), Which), Plan.ChangedNodeCount(), 0);
		TestEqual(*FString::Printf(TEXT("Wires added re-importing a table %s"), Which), Plan.AddedEdges.Num(), 0);
		TestEqual(*FString::Printf(TEXT("Wires removed re-importing a table %s"), Which), Plan.RemovedEdges.Num(), 0);
		TestEqual(*FString::Printf(TEXT("Wires left alone re-importing a table %s"), Which), Plan.UnstatedEdgeCount, bShowsNestingAndWiring ? 0 : 1);
		TestFalse(*FString::Printf(TEXT("Any node is planned as a move re-importing a table %s"), Which),
			Plan.Entries.ContainsByPredicate([](const FQuestNodePlanEntry& Entry) { return Entry.bMoved; }));

		Table->RemoveFromRoot();
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolverView_GateColumn, "SimpleQuest.Resolver.View.AGateColumnSpeaksForItsGate", QuestResolverViewTest::Flags)
bool FQuestResolverView_GateColumn::RunTest(const FString& Parameters)
{
	using namespace QuestResolverViewTest;
	FViewFixture Fixture;
	const UQuestImportMapping* Mapping = MakeViewMapping();

	auto Rows = [](FViewSource& Source, const TCHAR* UnlockAfter)
	{
		Source.Row(TEXT("first"), { { TEXT("type"), TEXT("objective") } });
		if (UnlockAfter) { Source.Row(TEXT("second"), { { TEXT("type"), TEXT("objective") }, { TEXT("unlock_after"), UnlockAfter } }); }
		else             { Source.Row(TEXT("second"), { { TEXT("type"), TEXT("objective") } }); }
	};

	// Somebody built a gate by hand and wired it into Second's Prerequisites pin. That pin takes one wire.
	UQuestlineNode_PrerequisiteAnd* HandBuilt = NewObject<UQuestlineNode_PrerequisiteAnd>(Fixture.Root, NAME_None, RF_Transactional);
	HandBuilt->CreateNewGuid();
	Fixture.Root->AddNode(HandBuilt, false, false);
	HandBuilt->PostPlacedNewNode();
	HandBuilt->AllocateDefaultPins();
	if (!HandBuilt->QuestGuid.IsValid()) { HandBuilt->QuestGuid = FGuid::NewGuid(); }

	UEdGraphPin* Prerequisites = Fixture.Second->GetPinByRole(EQuestPinRole::PrereqIn);
	UEdGraphPin* HandBuiltOut = HandBuilt->GetPinByRole(EQuestPinRole::PrereqOut);
	if (!TestNotNull(TEXT("Second's Prerequisites pin"), Prerequisites) || !TestNotNull(TEXT("The hand-built gate's output pin"), HandBuiltOut)) { return false; }
	HandBuiltOut->MakeLinkTo(Prerequisites);

	// Second waits on First. The column makes a gate, wired in from First and out to Second's Prerequisites pin - so the
	// column speaks for that pin, and the wire that was in it goes.
	{
		FViewSource Source;
		Rows(Source, TEXT("(first)"));
		FQuestInPlacePlan Plan;
		if (!Source.Plan(Mapping, Fixture.Graph, Plan)) { AddError(Source.Error); return false; }
		TestEqual(TEXT("Wires added for a new gate"), Plan.AddedEdges.Num(), 2);
		TestEqual(TEXT("Wires removed from the pin the new gate takes over"), Plan.RemovedEdges.Num(), 1);
		FQuestApplyResult Result;
		Source.Apply(Fixture.Graph, Plan, Result);
		TestNotNull(TEXT("The gate, beside the Step it guards"), FViewFixture::FindByKey(Fixture.Root, TEXT("second__unlock_after")));
		TestEqual(TEXT("Wires into Second's Prerequisites pin once the gate is in"), Prerequisites->LinkedTo.Num(), 1);
		TestFalse(TEXT("The hand-built gate is still wired into Second"), HandBuiltOut->LinkedTo.Contains(Prerequisites));
	}

	// The same source again: the gate is as the cell describes it.
	{
		FViewSource Source;
		Rows(Source, TEXT("(first)"));
		FQuestInPlacePlan Plan;
		if (!Source.Plan(Mapping, Fixture.Graph, Plan)) { AddError(Source.Error); return false; }
		TestEqual(TEXT("Wires added by a gate cell that has not changed"), Plan.AddedEdges.Num(), 0);
		TestEqual(TEXT("Wires removed by a gate cell that has not changed"), Plan.RemovedEdges.Num(), 0);
	}

	// A source with no such column says nothing about the gate.
	{
		FViewSource Source;
		Rows(Source, nullptr);
		FQuestInPlacePlan Plan;
		if (!Source.Plan(Mapping, Fixture.Graph, Plan)) { AddError(Source.Error); return false; }
		TestEqual(TEXT("Wires removed by a source with no gate column"), Plan.RemovedEdges.Num(), 0);
		TestEqual(TEXT("Wires left alone by a source with no gate column"), Plan.UnstatedEdgeCount, 3);
	}

	// The cell is there and blank: no gate. Its two wires go, and the wire from First to Second, which no column speaks
	// for, stays.
	{
		FViewSource Source;
		Rows(Source, TEXT(""));
		FQuestInPlacePlan Plan;
		if (!Source.Plan(Mapping, Fixture.Graph, Plan)) { AddError(Source.Error); return false; }
		TestEqual(TEXT("Wires removed by a blank gate cell"), Plan.RemovedEdges.Num(), 2);
		TestEqual(TEXT("Wires left alone by a blank gate cell"), Plan.UnstatedEdgeCount, 1);
		FQuestApplyResult Result;
		Source.Apply(Fixture.Graph, Plan, Result);
		TestTrue(TEXT("First still leads to Second once the gate is unwired"), FViewFixture::IsWired(Fixture.First, Fixture.Second));
	}
	return true;
}

// Logged as "a mapped re-import warns once per nested-object row". An export through a Mapping keeps rewards in their own
// tables, in our own shape, and reading one back asked each of those rows what kind of node it was.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolverView_NestedObjectRows, "SimpleQuest.Resolver.View.NestedObjectRowsPassThroughAMapping", QuestResolverViewTest::Flags)
bool FQuestResolverView_NestedObjectRows::RunTest(const FString& Parameters)
{
	using namespace QuestResolverViewTest;
	const UQuestImportMapping* Mapping = MakeViewMapping();

	FViewSource Source;
	Source.Row(TEXT("first"), { { TEXT("type"), TEXT("objective") } });
	FQuestDataTable Rewards;
	FQuestDataRow Reward;
	Reward.Key = TEXT("first/Rewards[0]");
	Reward.Cells.Add(TEXT("class"), FQuestDataValue::MakeString(TEXT("XPReward")));
	Rewards.Columns.Add(TEXT("class"));
	Rewards.Rows.Add(MoveTemp(Reward));
	Source.Bundle.TablesByType.Add(TEXT("xp_reward"), MoveTemp(Rewards));

	TArray<FString> Warnings;
	TestTrue(TEXT("A mapped source that carries a reward's row is read"), QuestBundle_ApplyMapping(Source.Bundle, *Mapping, Warnings));
	TestEqual(TEXT("Warnings about the reward's row"), Warnings.Num(), 0);
	TestEqual(TEXT("The reward row's class, untouched"), Source.Bundle.TablesByType[TEXT("xp_reward")].Rows[0].Get(TEXT("class")), FString(TEXT("XPReward")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolverView_NestingColumnGuards, "SimpleQuest.Resolver.View.ANestingColumnTheOtherSideLacksIsRefused", QuestResolverViewTest::Flags)
bool FQuestResolverView_NestingColumnGuards::RunTest(const FString& Parameters)
{
	using namespace QuestResolverViewTest;
	UQuestImportMapping* Mapping = MakeViewMapping();
	Mapping->NestingColumn = TEXT("parent");

	// Coming in: the source has no such column.
	TArray<FText> Errors;
	TestFalse(TEXT("A source without the Mapping's nesting column passes the guard"),
		ValidateMappingAgainstSource(*Mapping, { FName(TEXT("type")) }, { TEXT("objective") }, Errors));
	TestTrue(TEXT("The refusal names the column"), Errors.ContainsByPredicate([](const FText& Error) { return Error.ToString().Contains(TEXT("parent")); }));
	Errors.Reset();
	TestTrue(TEXT("A source with the Mapping's nesting column passes the guard"),
		ValidateMappingAgainstSource(*Mapping, { FName(TEXT("type")), FName(TEXT("parent")) }, { TEXT("objective") }, Errors));

	// Going out: the table's row struct has no such field.
	UDataTable* Table = NewObject<UDataTable>(GetTransientPackage(), TEXT("DT_ViewNoNestingField"));
	Table->RowStruct = FQuestResolverTestRow::StaticStruct();
	Table->AddToRoot();

	FQuestDataBundle Bundle;
	FQuestDataTable Content;
	FQuestDataRow Row;
	Row.Key = TEXT("first");
	Row.Cells.Add(TEXT("type"), FQuestDataValue::MakeString(TEXT("objective")));
	Row.Cells.Add(TEXT("parent"), FQuestDataValue::MakeString(TEXT("root")));
	Content.Rows.Add(MoveTemp(Row));
	Bundle.TablesByType.Add(TEXT("content"), MoveTemp(Content));

	FQuestInPlacePlan Plan;
	PlanQuestRowsIntoTable(Bundle, *Table, *Mapping, Plan);
	TestTrue(TEXT("A table with no field for the nesting column is refused, by name"), AnyContains(Plan.Refusals, TEXT("'parent'")));

	Table->RemoveFromRoot();
	return true;
}

// Logged as "a row naming itself as its own container is accepted". A studio's nesting column is typed by hand, which
// puts that one mistyped cell away, and what followed was a hang or a broken questline.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolverView_NestedInsideItself, "SimpleQuest.Resolver.View.ARowCannotBeNestedInsideItself", QuestResolverViewTest::Flags)
bool FQuestResolverView_NestedInsideItself::RunTest(const FString& Parameters)
{
	using namespace QuestResolverViewTest;
	UQuestImportMapping* Mapping = MakeViewMapping();
	Mapping->NestingColumn = TEXT("parent");

	// A row that names itself.
	{
		FViewSource Source;
		Source.Row(TEXT("a"), { { TEXT("type"), TEXT("chapter") }, { TEXT("parent"), TEXT("a") } });
		TestFalse(TEXT("A source whose row names itself as the Quest it is inside is accepted"),
			QuestImport_ValidateBundle(Mapping, nullptr, Source.Bundle, Source.NodeRowsByKey, Source.AllRowKeys, Source.Warnings, Source.Error));
		TestTrue(TEXT("The refusal names the row"), Source.Error.Contains(TEXT("'a' is nested inside itself")));
	}

	// Two rows that name each other.
	{
		FViewSource Source;
		Source.Row(TEXT("a"), { { TEXT("type"), TEXT("chapter") }, { TEXT("parent"), TEXT("b") } })
		      .Row(TEXT("b"), { { TEXT("type"), TEXT("chapter") }, { TEXT("parent"), TEXT("a") } });
		TestFalse(TEXT("A source whose rows name each other as the Quests they are inside is accepted"),
			QuestImport_ValidateBundle(Mapping, nullptr, Source.Bundle, Source.NodeRowsByKey, Source.AllRowKeys, Source.Warnings, Source.Error));
		TestTrue(TEXT("The refusal says a row is nested inside itself"), Source.Error.Contains(TEXT("is nested inside itself")));
	}

	// A row that moves a Quest into a Quest it already holds. The source has no row for the inner one, so the rows alone
	// don't show the loop. Only the plan, which knows where the inner one sits, can.
	{
		FViewFixture Fixture;
		FViewFixture::Keyed(Place<UQuestlineNode_Quest>(Fixture.Chapter->GetInnerGraph(), TEXT("Nested")), TEXT("nested"));

		FViewSource Source;
		Source.Row(TEXT("chapter"), { { TEXT("type"), TEXT("chapter") }, { TEXT("parent"), TEXT("nested") } });
		FQuestInPlacePlan Plan;
		if (!Source.Plan(Mapping, Fixture.Graph, Plan)) { AddError(Source.Error); return false; }
		TestTrue(TEXT("Moving a Quest into a Quest it holds is refused"), AnyContains(Plan.Refusals, TEXT("cannot be moved inside itself")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolverView_FormatsSayWhatTheyCarry, "SimpleQuest.Resolver.View.AFormatSaysWhetherItListsConnections", QuestResolverViewTest::Flags)
bool FQuestResolverView_FormatsSayWhatTheyCarry::RunTest(const FString& Parameters)
{
	using namespace QuestResolverViewTest;

	// Our own shape, with no wires at all - the case a count of edges cannot tell from a source with no list.
	FViewSource Written;
	Written.Row(TEXT("first"), { { TEXT("class"), TEXT("QuestlineNode_Step") }, { TEXT("graph"), TEXT("root") } });

	TMap<FString, FString> TsvFiles;
	for (const TCHAR* FormatName : { TEXT("TSV"), TEXT("JSON") })
	{
		const TUniquePtr<ISimpleQuestDataFormat> Format = FQuestDataFormatRegistry::Get().Create(FormatName);
		if (!Format) { AddError(FString::Printf(TEXT("No format named %s is registered"), FormatName)); return false; }

		TMap<FString, FString> Files;
		FQuestDataBundle Read;
		if (!Format->WriteBundle(Written.Bundle, Files) || !Format->ReadBundle(Files, Read))
		{
			AddError(FString::Printf(TEXT("%s could not write and read back a questline with no wires"), FormatName));
			return false;
		}
		TestTrue(*FString::Printf(TEXT("%s says it lists connections when the list is empty"), FormatName), Read.bHasEdgeTable);
		if (FCString::Strcmp(FormatName, TEXT("TSV")) == 0) { TsvFiles = Files; }
	}

	// The same files with the list of connections taken out: a studio's own table, with no such file.
	TestEqual(TEXT("Files removed as the list of connections"), TsvFiles.Remove(TEXT("edges.tsv")), 1);
	FQuestDataBundle NoList;
	const TUniquePtr<ISimpleQuestDataFormat> Tsv = FQuestDataFormatRegistry::Get().Create(TEXT("TSV"));
	if (!Tsv->ReadBundle(TsvFiles, NoList)) { AddError(TEXT("TSV could not read the files without the list of connections")); return false; }
	TestFalse(TEXT("TSV says it lists connections when no file holds any"), NoList.bHasEdgeTable);

	// A format somebody wrote before the flag existed returns edges and says nothing. The edges say it for them.
	FViewSource Older;
	Older.Row(TEXT("first"), { { TEXT("class"), TEXT("QuestlineNode_Step") }, { TEXT("graph"), TEXT("root") } })
	     .Row(TEXT("second"), { { TEXT("class"), TEXT("QuestlineNode_Step") }, { TEXT("graph"), TEXT("root") } });
	Older.Bundle.Edges.Add({ TEXT("first"), TEXT("activates()"), TEXT("second") });
	if (!QuestImport_ValidateBundle(nullptr, nullptr, Older.Bundle, Older.NodeRowsByKey, Older.AllRowKeys, Older.Warnings, Older.Error))
	{
		AddError(Older.Error);
		return false;
	}
	TestTrue(TEXT("A bundle that arrives with edges counts as listing its connections"), Older.Bundle.bHasEdgeTable);
	return true;
}

#endif


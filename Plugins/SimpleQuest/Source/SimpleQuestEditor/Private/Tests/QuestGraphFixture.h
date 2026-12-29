// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#if WITH_DEV_AUTOMATION_TESTS

#include "EdGraph/EdGraph.h"
#include "Editor.h"
#include "Framework/Notifications/NotificationManager.h"
#include "Graph/QuestlineGraphSchema.h"
#include "ISimpleQuestEditorModule.h"
#include "Display/QuestDisplayData.h"
#include "Nodes/QuestlineNode_Entry.h"
#include "Nodes/QuestlineNode_Quest.h"
#include "Nodes/QuestlineNode_Step.h"
#include "Objectives/CountingQuestObjective.h"
#include "Quests/QuestlineGraph.h"
#include "Types/QuestPinRole.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

/**
 * Shared questline fixtures for automation tests. Extracted from the compile-churn tests once a second suite needed the
 * same thing - a real questline graph with a real EdGraph - so the two cannot drift apart into subtly different notions
 * of what a minimal questline is.
 */
namespace QuestTestFixtures
{
	static const FString FixtureDisplayName = TEXT("Fixture Display Name");
	static const FString FixtureDescription = TEXT("Fixture description text.");

	/** The first node of a type in Graph. With a label, the content node that has it. */
	template <typename TNode>
	TNode* Find(const UEdGraph* Graph, const TCHAR* Label = nullptr)
	{
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			const UQuestlineNode_ContentBase* Content = Cast<UQuestlineNode_ContentBase>(Node);
			if (Label && (!Content || Content->NodeLabel.ToString() != Label)) continue;
			if (TNode* Typed = Cast<TNode>(Node)) return Typed;
		}
		return nullptr;
	}

	/** A content node placed the way the editor places one, which gives it an identity and gives a Quest its inner graph. */
	template <typename TNode>
	TNode* Place(UEdGraph* Graph, const TCHAR* Label)
	{
		TNode* Node = NewObject<TNode>(Graph, NAME_None, RF_Transactional);
		Node->CreateNewGuid();
		Graph->AddNode(Node, false, false);
		Node->PostPlacedNewNode();
		Node->NodeLabel = FText::FromString(Label);
		if (UQuestlineNode_Step* Step = Cast<UQuestlineNode_Step>(static_cast<UEdGraphNode*>(Node)))
		{
			Step->ObjectiveClass = UCountingQuestObjective::StaticClass();   // a Step without one doesn't compile
		}
		Node->AllocateDefaultPins();
		return Node;
	}

	inline void Wire(const UQuestlineNodeBase* From, const UQuestlineNodeBase* To)
	{
		UEdGraphPin* Input = To->GetPinByRole(EQuestPinRole::ExecIn);
		if (!Input) Input = To->FindPin(TEXT("Outcome"), EGPD_Input);   // an Exit's only input

		// The engine ignores a wire to nothing without a word, and a test would go on without it.
		if (ensure(Input)) From->GetPinByRole(EQuestPinRole::AnyOutcomeOut)->MakeLinkTo(Input);
	}

	/** Runs Refresh from Sources on a Quest's Entry node, and wires each pin it adds to Target. */
	inline void StartFromEachSource(const UQuestlineNode_Quest* Quest, const UQuestlineNode_ContentBase* Target)
	{
		UQuestlineNode_Entry* Entry = Find<UQuestlineNode_Entry>(Quest->GetInnerGraph());
		Entry->ImportOutcomePinsFromParent();
		TArray<UEdGraphPin*> SignalPins;
		Entry->GetPinsByRole(EQuestPinRole::NamedOutcomeOut, SignalPins);
		for (UEdGraphPin* Pin : SignalPins) { Pin->MakeLinkTo(Target->GetPinByRole(EQuestPinRole::ExecIn)); }
	}

	/** How many toasts the editor has on screen. It gives each one a window of its own, so this counts those. */
	inline int32 ToastsOnScreen()
	{
		TArray<TSharedRef<SWindow>> Windows;
		FSlateNotificationManager::Get().GetWindows(Windows);
		return Windows.Num();
	}

	/**
	 * Undoes the last transaction as the editor's Undo command does, without the "Undo: ..." toast the editor shows for one. The
	 * switch is the editor's own, and with it set no toast is made at all.
	 */
	inline bool UndoWithoutToast()
	{
		FGuardValue_Bitfield(GEditor->bSquelchTransactionNotification, true);
		return GEditor->UndoTransaction();
	}

	/** Redoes it as the editor's Redo command does, without the "Redo: ..." toast. */
	inline bool RedoWithoutToast()
	{
		FGuardValue_Bitfield(GEditor->bSquelchTransactionNotification, true);
		return GEditor->RedoTransaction();
	}

	/**
	 * A questline built from nothing, in a real but never-saved package.
	 *
	 * Real, not transient, because UPackage::SetDirtyFlag skips dirty tracking entirely for the transient package - a
	 * transient fixture reports "not dirty" no matter what the compile did, which makes any dirty assertion vacuous.
	 *
	 * Built rather than duplicated from shipped content so the tests survive that content being renamed, re-authored, or
	 * slimmed.
	 *
	 * It DOES carry a display payload, and that is deliberate. An earlier version omitted one to avoid cleaning up the
	 * compiled display ini - but the ini is written by the module's batch entry points, not by Compile() itself, so a
	 * test driving the compiler directly never reaches it. The payload costs nothing and covers a real defect class.
	 */
	struct FCompileFixture
	{
		UQuestlineGraph* Graph = nullptr;
		UPackage* Package = nullptr;
		UQuestDisplayData* DisplayData = nullptr;

		explicit FCompileFixture(const TCHAR* PackageName)
		{
			Package = CreatePackage(PackageName);
			if (!Package) return;

			Graph = NewObject<UQuestlineGraph>(Package, UQuestlineGraph::StaticClass(),
				TEXT("QL_CompileFixture"), RF_Public | RF_Standalone | RF_Transactional);

			// Explicitly named so its path is identical on every compile - an auto-numbered name would show up as
			// drift in the stability test, since compiled nodes reference this object by path.
			DisplayData = NewObject<UQuestDisplayData>(Graph, UQuestDisplayData::StaticClass(), TEXT("DA_CompileFixture"));

			// Mirrors UQuestlineGraphFactory::FactoryCreateNew - the schema's default nodes are what give the graph its
			// Entry, and the compiler walks from there.
			Graph->QuestlineEdGraph = NewObject<UEdGraph>(Graph, NAME_None, RF_Transactional);
			Graph->QuestlineEdGraph->Schema = UQuestlineGraphSchema::StaticClass();
			Graph->QuestlineEdGraph->GetSchema()->CreateDefaultNodesForGraph(*Graph->QuestlineEdGraph);

			AddStep(TEXT("First"));
			AddStep(TEXT("Second"));
		}

		/** Compiling registers the fixture's tags into the project config, so drop them again. Registering an empty set is
		    the same route an asset deletion takes: the module diffs against the previous registration and removes the rest. */
		~FCompileFixture()
		{
			Discard(Graph);
			for (UQuestlineGraph* Copy : Duplicates) { Discard(Copy); }
		}

		/** Duplicates the questline into a package of its own, as the Content Browser does. The copy goes when the fixture does. */
		UQuestlineGraph* Duplicate(const TCHAR* PackageName, const TCHAR* AssetName)
		{
			UQuestlineGraph* Copy = DuplicateObject<UQuestlineGraph>(Graph, CreatePackage(PackageName), AssetName);
			if (Copy) { Duplicates.Add(Copy); }
			return Copy;
		}

		void AddStep(const TCHAR* Label)
		{
			UQuestlineNode_Step* Step = NewObject<UQuestlineNode_Step>(Graph->QuestlineEdGraph, NAME_None, RF_Transactional);
			Step->CreateNewGuid();
			Step->NodeLabel = FText::FromString(Label);

			// The compiler errors out on a Step with no objective class, so the fixture needs a real one. Which objective is
			// irrelevant here - nothing exercises its behavior, only that the node compiles.
			Step->ObjectiveClass = UCountingQuestObjective::StaticClass();

			// Display payload on every step, so a compiled node that stops carrying it has somewhere to be caught.
			Step->DisplayName = FText::FromString(FixtureDisplayName);
			Step->Description = FText::FromString(FixtureDescription);
			Step->DisplayData = DisplayData;

			Step->AllocateDefaultPins();
			Graph->QuestlineEdGraph->AddNode(Step, false, false);
		}

		bool IsValid() const { return Graph != nullptr && Package != nullptr; }

	private:
		TArray<UQuestlineGraph*> Duplicates;

		static void Discard(UQuestlineGraph* Questline)
		{
			if (!Questline) return;
			ISimpleQuestEditorModule::Get().RegisterCompiledTags(Questline->GetPackage()->GetName(), TArray<FName>());
			Questline->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_DoNotDirty);
		}
	};
}

#endif


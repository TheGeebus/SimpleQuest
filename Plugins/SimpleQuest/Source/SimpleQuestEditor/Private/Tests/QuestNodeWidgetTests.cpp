// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "EdGraph/EdGraph.h"
#include "GameplayTagContainer.h"
#include "Graph/QuestlineGraphSchema.h"
#include "Input/HittestGrid.h"
#include "Misc/AutomationTest.h"
#include "NodeFactory.h"
#include "Nodes/QuestlineNode_Exit.h"
#include "Nodes/QuestlineNodeBase.h"
#include "Nodes/Utility/QuestlineNode_SetBlocked.h"
#include "Nodes/Utility/QuestlineNode_UtilityBase.h"
#include "Quests/QuestlineGraph.h"
#include "Rendering/DrawElements.h"
#include "SGraphNode.h"
#include "UObject/Package.h"
#include "UObject/UObjectHash.h"
#include "Utilities/ScopedFixtureGameplayTags.h"
#include "Widgets/SVirtualWindow.h"

namespace QuestNodeWidgetTest
{
	constexpr EAutomationTestFlags Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** The size a node's widget has in each of its first frames: measured, then drawn, as the graph panel does with a rebuilt node. */
	TArray<FVector2D> SizeInEachFrame(UEdGraphNode* Node, int32 NumFrames)
	{
		const TSharedRef<SVirtualWindow> Window = SNew(SVirtualWindow).Size(FVector2D(2048, 2048));
		const TSharedPtr<SGraphNode> Widget = FNodeFactory::CreateNodeWidget(Node);
		TArray<FVector2D> Sizes;
		for (int32 Frame = 0; Frame < NumFrames; ++Frame)
		{
			Widget->MarkPrepassAsDirty();
			Widget->SlatePrepass(1.f);
			const FVector2D Size(Widget->GetDesiredSize());
			Sizes.Add(Size);

			FHittestGrid HitTestGrid;
			FSlateWindowElementList Elements(Window);
			const FPaintArgs PaintArgs(nullptr, HitTestGrid, FVector2D::ZeroVector, /*InCurrentTime=*/ Frame / 60.0, /*InDeltaTime=*/ 1.f / 60.f);
			Widget->Paint(PaintArgs, FGeometry::MakeRoot(Size, FSlateLayoutTransform()), FSlateRect(0.f, 0.f, 2048.f, 2048.f), Elements,
				/*LayerId=*/ 0, FWidgetStyle(), /*bParentEnabled=*/ true);
		}
		return Sizes;
	}
}

/**
 * Every node is drawn at its full size in the first frame. The graph rebuilds its nodes whenever it changes, so one that starts
 * small and grows a frame later flickers on every edit. Covers every node class there is. The ones that show tags get three of
 * different lengths, and the last check makes sure those tags take up room, so a node that never shows them can't pass.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeWidget_FullSizeInFirstFrame, "SimpleQuest.Node.FullSizeInFirstFrame", QuestNodeWidgetTest::Flags)
bool FQuestNodeWidget_FullSizeInFirstFrame::RunTest(const FString& Parameters)
{
	using namespace QuestNodeWidgetTest;

	FGameplayTag Short, Longer, Longest;
	const FScopedFixtureGameplayTags FixtureTags(TEXT("SimpleQuest"), TEXT("SimpleQuest"), {
		{ Short,   TEXT("SimpleQuest.Questline.NodeWidgetTest.A") },
		{ Longer,  TEXT("SimpleQuest.Questline.NodeWidgetTest.LongerName") },
		{ Longest, TEXT("SimpleQuest.Questline.NodeWidgetTest.TheLongestNameOfTheThree") },
	});

	// Inside a questline, since a content node looks up its compiled tag through the questline it is in
	UEdGraph* Graph = NewObject<UEdGraph>(NewObject<UQuestlineGraph>(GetTransientPackage()), NAME_None, RF_Transactional);
	Graph->Schema = UQuestlineGraphSchema::StaticClass();
	auto NewNode = [Graph](UClass* Class)
	{
		UEdGraphNode* Node = NewObject<UEdGraphNode>(Graph, Class, NAME_None, RF_Transactional);
		Node->CreateNewGuid();
		Node->AllocateDefaultPins();
		Graph->AddNode(Node, false, false);
		return Node;
	};

	TArray<UClass*> NodeClasses;
	GetDerivedClasses(UQuestlineNodeBase::StaticClass(), NodeClasses);
	for (UClass* Class : NodeClasses)
	{
		if (Class->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists)) continue;

		UEdGraphNode* Node = NewNode(Class);
		if (UQuestlineNode_UtilityBase* Utility = Cast<UQuestlineNode_UtilityBase>(Node))
		{
			Utility->SetTargetQuestTags(FGameplayTagContainer::CreateFromArray(TArray<FGameplayTag>{ Short, Longer, Longest }));
		}
		else if (UQuestlineNode_Exit* Exit = Cast<UQuestlineNode_Exit>(Node))
		{
			Exit->OutcomeTag = Longest;
		}

		const TArray<FVector2D> Sizes = SizeInEachFrame(Node, 4);
		TestEqual(*FString::Printf(TEXT("%s: its size in the first frame, and the size it settles at"), *Class->GetName()), Sizes[0], Sizes.Last());
	}

	UQuestlineNode_SetBlocked* Empty = CastChecked<UQuestlineNode_SetBlocked>(NewNode(UQuestlineNode_SetBlocked::StaticClass()));
	UQuestlineNode_SetBlocked* Tagged = CastChecked<UQuestlineNode_SetBlocked>(NewNode(UQuestlineNode_SetBlocked::StaticClass()));
	Tagged->SetTargetQuestTags(FGameplayTagContainer::CreateFromArray(TArray<FGameplayTag>{ Short, Longer, Longest }));
	TestTrue(TEXT("a Set Blocked node with three tags is taller in its first frame than one with none"),
		SizeInEachFrame(Tagged, 1)[0].Y > SizeInEachFrame(Empty, 1)[0].Y);
	return true;
}

#endif


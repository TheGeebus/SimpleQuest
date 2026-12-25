// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Nodes/Slate/SGraphNode_UtilityNode.h"
#include "Framework/Application/SlateApplication.h"
#include "Nodes/Utility/QuestlineNode_UtilityBase.h"
#include "Nodes/Utility/QuestlineNode_ClearBlocked.h"
#include "Nodes/Utility/QuestlineNode_SetBlocked.h"
#include "Nodes/Utility/QuestlineNode_StartQuestline.h"
#include "Nodes/Utility/QuestlineNode_PrereqGate.h"
#include "Nodes/Utility/QuestlineNode_Reward.h"
#include "PropertyCustomizationHelpers.h"
#include "Quests/QuestlineGraph.h"
#include "SGraphPin.h"
#include "SGameplayTagContainerCombo.h"
#include "ScopedTransaction.h"
#include "GraphEditorSettings.h"
#include "IDocumentation.h"
#include "SCommentBubble.h"
#include "TutorialMetaData.h"
#include "Nodes/Slate/SGraphNode_QuestContentHelpers.h"
#include "Rewards/QuestRewardBase.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SSpacer.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/SToolTip.h"


#define LOCTEXT_NAMESPACE "SGraphNode_UtilityNode"

// On-node reward summary text/chevron color. Muted so the list reads as secondary info, not authoring.
static const FLinearColor REWARD_SUMMARY_COLOR = FLinearColor(0.65f, 0.65f, 0.7f, 1.f);

void SGraphNode_UtilityNode::Construct(const FArguments& InArgs, UEdGraphNode* InNode)
{
	GraphNode = InNode;
	UtilityNode = Cast<UQuestlineNode_UtilityBase>(InNode);
	SetCursor(EMouseCursor::CardinalCross);
	UpdateGraphNode();
}

void SGraphNode_UtilityNode::UpdateGraphNode()
{
	InputPins.Empty();
	OutputPins.Empty();
	RightNodeBox.Reset();
	LeftNodeBox.Reset();

	SetupErrorReporting();

	const UGraphEditorSettings* EditorSettings = GetDefault<UGraphEditorSettings>();

	// ── Title area ─────────────────────────────────────────────
	TSharedPtr<SNodeTitle> NodeTitle = SNew(SNodeTitle, GraphNode);

	IconColor = FLinearColor::White;
	const FSlateBrush* IconBrush = nullptr;
	if (GraphNode && GraphNode->ShowPaletteIconOnNode())
	{
		IconBrush = GraphNode->GetIconAndTint(IconColor).GetOptionalIcon();
	}

	TSharedRef<SOverlay> DefaultTitleAreaWidget =
		SNew(SOverlay)
		+ SOverlay::Slot()
		.HAlign(HAlign_Fill)
		.VAlign(VAlign_Fill)
		[
			SNew(SImage)
			.Image(FAppStyle::GetBrush("Graph.Node.TitleGloss"))
			.ColorAndOpacity(this, &SGraphNode::GetNodeTitleIconColor)
		]
		+ SOverlay::Slot()
		.HAlign(HAlign_Fill)
		.VAlign(VAlign_Fill)
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush("Graph.Node.ColorSpill"))
			.Padding(TitleBorderMargin)
			.BorderBackgroundColor(this, &SGraphNode::GetNodeTitleColor)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.VAlign(VAlign_Top)
				.Padding(FMargin(0.f, 0.f, 4.f, 0.f))
				.AutoWidth()
				[
					SNew(SImage)
					.Image(IconBrush)
					.ColorAndOpacity(this, &SGraphNode::GetNodeTitleIconColor)
				]
				+ SHorizontalBox::Slot()
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot()
					.AutoHeight()
					[
						CreateTitleWidget(NodeTitle)
					]
					+ SVerticalBox::Slot()
					.AutoHeight()
					[
						NodeTitle.ToSharedRef()
					]
				]
			]
		]
		+ SOverlay::Slot()
		.VAlign(VAlign_Top)
		[
			SNew(SBorder)
			.Visibility(EVisibility::HitTestInvisible)
			.BorderImage(FAppStyle::GetBrush("Graph.Node.TitleHighlight"))
			.BorderBackgroundColor(this, &SGraphNode::GetNodeTitleIconColor)
			[
				SNew(SSpacer)
				.Size(FVector2D(20, 20))
			]
		];

	SetDefaultTitleAreaWidget(DefaultTitleAreaWidget);

	// ── Tooltip ────────────────────────────────────────────────
	if (!SWidget::GetToolTip().IsValid())
	{
		TSharedRef<SToolTip> DefaultToolTip = IDocumentation::Get()->CreateToolTip(
			TAttribute<FText>(this, &SGraphNode::GetNodeTooltip), nullptr,
			GraphNode->GetDocumentationLink(), GraphNode->GetDocumentationExcerptName());
		SetToolTip(DefaultToolTip);
	}

	// ── Inner content ──────────────────────────────────────────
	FGraphNodeMetaData TagMeta(TEXT("Graphnode"));
	PopulateMetaTag(&TagMeta);

	TSharedPtr<SVerticalBox> InnerVerticalBox = SNew(SVerticalBox)

		// Title
		+ SVerticalBox::Slot()
		.AutoHeight()
		.HAlign(HAlign_Fill)
		.VAlign(VAlign_Top)
		.Padding(EditorSettings->GetNonPinNodeBodyPadding())
		[
			DefaultTitleAreaWidget
		]
		
		+ SVerticalBox::Slot()
		.AutoHeight()
		.HAlign(HAlign_Fill)
		[
			CreatePinContentArea()
		]

		// Authoring row - varies by utility node type:
		//   - Asset picker for StartQuestline (selects the questline graph asset to activate).
		//   - Tag picker for SetBlocked / ClearBlocked (selects the target quest tags).
		//   - None for PrereqGate (authoring lives in the wired Prerequisites input pin; no UPROPERTY to surface here).
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(FMargin(10.f, 4.f, 10.f, 4.f))
		[
			Cast<UQuestlineNode_Reward>(UtilityNode)       ? CreateRewardSummaryWidget()
			: Cast<UQuestlineNode_PrereqGate>(UtilityNode) ? SNullWidget::NullWidget
				: (UsesGraphAssetPicker() ? CreateGraphAssetPickerWidget() : CreateTagPickerWidget())
		]

		// Optional toggles row - SetBlocked and ClearBlocked have checkboxes here. CreateTogglesWidget returns SNullWidget for
		// any other utility node type, so the slot collapses to zero size in those cases (padding lives inside the wrapper widget).
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.f, 0.f, 0.f, 4.f)
		[
			CreateTogglesWidget()
		];

	// Enabled state widget
	TSharedPtr<SWidget> EnabledStateWidget = GetEnabledStateWidget();
	if (EnabledStateWidget.IsValid())
	{
		InnerVerticalBox->AddSlot()
			.AutoHeight()
			.HAlign(HAlign_Fill)
			.VAlign(VAlign_Top)
			[
				EnabledStateWidget.ToSharedRef()
			];
	}

	InnerVerticalBox->AddSlot()
		.AutoHeight()
		.Padding(EditorSettings->GetNonPinNodeBodyPadding())
		[
			ErrorReporting->AsWidget()
		];

	this->GetOrAddSlot(ENodeZone::Center)
		.HAlign(HAlign_Center)
		.VAlign(VAlign_Center)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(SOverlay)
				.AddMetaData<FGraphNodeMetaData>(TagMeta)
				+ SOverlay::Slot()
				.Padding(EditorSettings->GetNonPinNodeBodyPadding())
				[
					SNew(SImage)
					.Image(GetNodeBodyBrush())
					.ColorAndOpacity(this, &SGraphNode::GetNodeBodyColor)
				]
				+ SOverlay::Slot()
				[
					InnerVerticalBox.ToSharedRef()
				]
			]
		];

	// Comment bubble
	TSharedPtr<SCommentBubble> CommentBubble;
	const FSlateColor CommentColor = GetDefault<UGraphEditorSettings>()->DefaultCommentNodeTitleColor;

	SAssignNew(CommentBubble, SCommentBubble)
		.GraphNode(GraphNode)
		.Text(this, &SGraphNode::GetNodeComment)
		.OnTextCommitted(this, &SGraphNode::OnCommentTextCommitted)
		.OnToggled(this, &SGraphNode::OnCommentBubbleToggled)
		.ColorAndOpacity(CommentColor)
		.AllowPinning(true)
		.EnableTitleBarBubble(true)
		.EnableBubbleCtrls(true)
		.GraphLOD(this, &SGraphNode::GetCurrentLOD)
		.IsGraphNodeHovered(this, &SGraphNode::IsHovered);

	GetOrAddSlot(ENodeZone::TopCenter)
		.SlotOffset2f(TAttribute<FVector2f>(CommentBubble.Get(), &SCommentBubble::GetOffset2f))
		.SlotSize2f(TAttribute<FVector2f>(CommentBubble.Get(), &SCommentBubble::GetSize2f))
		.AllowScaling(TAttribute<bool>(CommentBubble.Get(), &SCommentBubble::IsScalingAllowed))
		[
			CommentBubble.ToSharedRef()
		];

	CreatePinWidgets();
}

TSharedRef<SWidget> SGraphNode_UtilityNode::CreatePinContentArea()
{
	TSharedRef<SHorizontalBox> PinBox = SNew(SHorizontalBox)
		+ SHorizontalBox::Slot()
		.HAlign(HAlign_Left)
		.VAlign(VAlign_Center)
		.FillWidth(1.0f)
		[
			SAssignNew(LeftNodeBox, SVerticalBox)
		]
		+ SHorizontalBox::Slot()
		.HAlign(HAlign_Right)
		.VAlign(VAlign_Center)
		.AutoWidth()
		.Padding(20.f, 0.f, 0.f, 0.f)
		[
			SAssignNew(RightNodeBox, SVerticalBox)
		];

	return PinBox;
}

void SGraphNode_UtilityNode::CreatePinWidgets()
{
	for (UEdGraphPin* CurPin : GraphNode->Pins)
	{
		if (!CurPin->bHidden)
		{
			TSharedPtr<SGraphPin> NewPin = CreatePinWidget(CurPin);
			check(NewPin.IsValid());
			AddPin(NewPin.ToSharedRef());
		}
	}
}

void SGraphNode_UtilityNode::AddPin(const TSharedRef<SGraphPin>& PinToAdd)
{
	PinToAdd->SetOwner(SharedThis(this));
	// Label rendering: hide when the node returns an empty display name (matches the utility-base default that
	// suppresses labels on single-input/single-output nodes). Nodes whose geometry requires disambiguation
	// (PrereqGate's two same-direction inputs) override GetPinDisplayName to return a non-empty label and the
	// widget renders it.
	UEdGraphPin* PinObj = PinToAdd->GetPinObj();
	UQuestlineNodeBase* OwningNode = PinObj ? Cast<UQuestlineNodeBase>(PinObj->GetOwningNode()) : nullptr;
	const bool bHasLabel = OwningNode && !OwningNode->GetPinDisplayName(PinObj).IsEmpty();
	PinToAdd->SetShowLabel(bHasLabel);

	if (PinToAdd->GetDirection() == EEdGraphPinDirection::EGPD_Input)
	{
		FMargin PinPadding = Settings->GetInputPinPadding();
		PinPadding.Top += 1.f;
		PinPadding.Bottom += 1.f;

		LeftNodeBox->AddSlot()
			.AutoHeight()
			.HAlign(HAlign_Left)
			.VAlign(VAlign_Center)
			.Padding(PinPadding)
			[
				PinToAdd
			];
		InputPins.Add(PinToAdd);
	}
	else
	{
		FMargin PinPadding = Settings->GetOutputPinPadding();
		PinPadding.Top += 1.f;
		PinPadding.Bottom += 1.f;

		RightNodeBox->AddSlot()
			.AutoHeight()
			.HAlign(HAlign_Right)
			.VAlign(VAlign_Center)
			.Padding(PinPadding)
			[
				PinToAdd
			];
		OutputPins.Add(PinToAdd);
	}
}

/** Ticks a widget and everything in it once, in Geometry. */
static void TickWithChildren(SWidget& Widget, const FGeometry& Geometry)
{
	if (Widget.GetCanTick()) Widget.Tick(Geometry, FSlateApplication::Get().GetCurrentTime(), 0.f);

	FChildren* Children = Widget.GetChildren();
	for (int32 i = 0; i < Children->Num(); ++i) TickWithChildren(Children->GetChildAt(i).Get(), Geometry);
}

TSharedRef<SWidget> SGraphNode_UtilityNode::CreateTagPickerWidget()
{
	FString FilterString = UtilityNode ? UtilityNode->GetTargetQuestTagsFilterString() : FString(TEXT("Quest"));

	const TSharedRef<SWidget> TagPicker = SNew(SWrapBox).PreferredSize(200.f).Orientation(Orient_Horizontal)
		+ SWrapBox::Slot().Padding(8.f, 0.f, 2.f, 0.f).VAlign(VAlign_Center)
		[
			SNew(STextBlock)
			.Text(UtilityNode ? UtilityNode->GetAuthoringTagsLabel() : LOCTEXT("DefaultTagsLabel", "Tags:"))
			.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
		]
		+ SWrapBox::Slot().Padding(4.f, 2.f, 0.f, 2.f)
		[
			SNew(SGameplayTagContainerCombo)
			.Filter(*FilterString)
			.TagContainer_Lambda([this]()
			{
				if (UtilityNode) return UtilityNode->GetTargetQuestTags();
				static const FGameplayTagContainer Empty;
				return Empty;
			})
			.OnTagContainerChanged_Lambda([this](const FGameplayTagContainer& NewTags)
			{
				OnTargetTagsChanged(NewTags);
			})
		];

	// The picker reads its tags when it is first measured, and makes a row for each one on its first tick. The graph rebuilds its
	// nodes on every change and draws them right away, so without this the node is drawn small, then grows, which shows as a
	// flicker. The geometry only has to be tall enough for every row to fit.
	TagPicker->SlatePrepass(1.f);
	TickWithChildren(TagPicker.Get(), FGeometry::MakeRoot(FVector2f(4096.f, 4096.f), FSlateLayoutTransform()));

	return TagPicker;
}

TSharedRef<SWidget> SGraphNode_UtilityNode::CreateRewardSummaryWidget()
{
	UQuestlineNode_Reward* RewardNode = Cast<UQuestlineNode_Reward>(UtilityNode);
	if (!RewardNode) return SNullWidget::NullWidget;

	// Each entry's class display name - the same label the details-panel class picker shows ("XP Reward",
	// "Loot Table Reward", a BP subclass by its asset name). A null entry (class not yet chosen) reads as "(empty)"
	// so a half-filled array still counts honestly. No config surfaced - just what's placed.
	TArray<FString> RewardClassNames;
	RewardClassNames.Reserve(RewardNode->Rewards.Num());
	for (const TObjectPtr<UQuestRewardBase>& Reward : RewardNode->Rewards)
	{
		RewardClassNames.Add(Reward ? Reward->GetClass()->GetDisplayNameText().ToString()
									: LOCTEXT("RewardEntryEmpty", "(empty)").ToString());
	}

	// Consistent with every other expandable node (Givers/Targets/Classes): "▸ Rewards: <first>", chevron reveals the
	// rest. Empty array collapses the whole row (helper returns a collapsed SBox), same as an empty giver list.
	return FQuestNodeSlateHelpers::BuildLabeledExpandableList(
		LOCTEXT("RewardsLabel", "Rewards"),
		RewardClassNames,
		REWARD_SUMMARY_COLOR,
		[RewardNode]() { return RewardNode->bRewardsExpanded; },
		[RewardNode]() { RewardNode->bRewardsExpanded = !RewardNode->bRewardsExpanded; });
}

void SGraphNode_UtilityNode::OnTargetTagsChanged(const FGameplayTagContainer& NewTags)
{
	TWeakObjectPtr<UQuestlineNode_UtilityBase> WeakUtility = UtilityNode;

	FQuestNodeSlateHelpers::CommitNodeEditDeferred(GraphNode,
		LOCTEXT("ChangeUtilityTags", "Change Utility Target Tags"),
		[WeakUtility, NewTags]()
		{
			if (UQuestlineNode_UtilityBase* Utility = WeakUtility.Get())
			{
				Utility->SetTargetQuestTags(NewTags);
			}
		});
}

/** One checkbox with a label, showing and editing one setting of the node. */
template <typename NodeType>
static TSharedRef<SWidget> MakeToggle(NodeType* Node, bool NodeType::* Setting, const FText& Label, const FText& ToolTip, const FText& TransactionText)
{
	const TWeakObjectPtr<NodeType> WeakNode = Node;
	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().AutoWidth()
		[
			SNew(SCheckBox)
			.IsChecked_Lambda([WeakNode, Setting]()
			{
				const NodeType* Shown = WeakNode.Get();
				return Shown && Shown->*Setting ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
			})
			.OnCheckStateChanged_Lambda([WeakNode, Setting, TransactionText](ECheckBoxState NewState)
			{
				const bool bNewValue = (NewState == ECheckBoxState::Checked);
				FQuestNodeSlateHelpers::CommitNodeEditDeferred(WeakNode.Get(), TransactionText, [WeakNode, Setting, bNewValue]()
				{
					if (NodeType* Edited = WeakNode.Get()) Edited->*Setting = bNewValue;
				});
			})
			.ToolTipText(ToolTip)
		]
		+ SHorizontalBox::Slot().Padding(4.f, 0.f, 0.f, 0.f).FillWidth(1.f).HAlign(HAlign_Left).VAlign(VAlign_Center)
		[
			SNew(STextBlock)
			.Text(Label)
			.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
		];
}

TSharedRef<SWidget> SGraphNode_UtilityNode::CreateTogglesWidget()
{
	const TSharedRef<SVerticalBox> Toggles = SNew(SVerticalBox);
	if (UQuestlineNode_SetBlocked* SetBlockedNode = Cast<UQuestlineNode_SetBlocked>(UtilityNode))
	{
		Toggles->AddSlot().AutoHeight()
		[
			MakeToggle(SetBlockedNode, &UQuestlineNode_SetBlocked::bAlsoDeactivateTargets,
				LOCTEXT("AlsoDeactivateLabel", "Also Deactivate"),
				LOCTEXT("AlsoDeactivateTooltip",
					"When checked, also issues a deactivation request for each target quest in addition to blocking it. By "
					"default, a target that is already running stays running, but it can't progress or complete until the "
					"block is cleared."),
				LOCTEXT("ChangeAlsoDeactivate", "Toggle Also Deactivate Targets"))
		];
		Toggles->AddSlot().AutoHeight().Padding(0.f, 4.f, 0.f, 0.f)
		[
			MakeToggle(SetBlockedNode, &UQuestlineNode_SetBlocked::bBlockInnerGraphs,
				LOCTEXT("BlockInnerGraphsLabel", "Block Inner Graphs"),
				LOCTEXT("BlockInnerGraphsTooltip",
					"Also block every Step and Quest inside each target, at any depth. When unchecked, what is already running "
					"inside goes on, but the target can't start again, and it doesn't complete until the block is cleared. "
					"Makes no difference for a Step."),
				LOCTEXT("ChangeBlockInnerGraphs", "Toggle Block Inner Graphs"))
		];
	}
	else if (UQuestlineNode_ClearBlocked* ClearBlockedNode = Cast<UQuestlineNode_ClearBlocked>(UtilityNode))
	{
		Toggles->AddSlot().AutoHeight()
		[
			MakeToggle(ClearBlockedNode, &UQuestlineNode_ClearBlocked::bUnblockInnerGraphs,
				LOCTEXT("UnblockInnerGraphsLabel", "Unblock Inner Graphs"),
				LOCTEXT("UnblockInnerGraphsTooltip",
					"Also unblock every Step and Quest inside each target, at any depth, even one that was blocked on its own. "
					"To lock a Step in a way that survives this, give it a prerequisite instead. Makes no difference for a Step."),
				LOCTEXT("ChangeUnblockInnerGraphs", "Toggle Unblock Inner Graphs"))
		];
	}
	else
	{
		return SNullWidget::NullWidget;
	}

	return SNew(SBox)
	.Padding(FMargin(18.f, 4.f, 10.f, 8.f))
	[
		Toggles
	];
}

bool SGraphNode_UtilityNode::UsesGraphAssetPicker() const
{
	return Cast<UQuestlineNode_StartQuestline>(UtilityNode) != nullptr;
}

TSharedRef<SWidget> SGraphNode_UtilityNode::CreateGraphAssetPickerWidget()
{
	UQuestlineNode_StartQuestline* StartNode = Cast<UQuestlineNode_StartQuestline>(UtilityNode);
	if (!StartNode) return SNullWidget::NullWidget;

	return SNew(SWrapBox).PreferredSize(220.f).Orientation(Orient_Horizontal)
		+ SWrapBox::Slot().Padding(8.f, 0.f, 2.f, 0.f).VAlign(VAlign_Center)
		[
			SNew(STextBlock)
			.Text(LOCTEXT("QuestlineGraphLabel", "Questline:"))
			.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
		]
		+ SWrapBox::Slot().Padding(4.f, 2.f, 0.f, 2.f)
		[
			SNew(SObjectPropertyEntryBox)
			.AllowedClass(UQuestlineGraph::StaticClass())
			.AllowClear(true)
			.DisplayBrowse(true)
			.DisplayUseSelected(true)
			.ObjectPath_Lambda([this]() -> FString
			{
				if (UQuestlineNode_StartQuestline* Start = Cast<UQuestlineNode_StartQuestline>(UtilityNode))
				{
					return Start->Graph.ToSoftObjectPath().ToString();
				}
				return FString();
			})
			.OnObjectChanged(this, &SGraphNode_UtilityNode::OnGraphAssetChanged)
		];
}

void SGraphNode_UtilityNode::OnGraphAssetChanged(const FAssetData& AssetData)
{
	UQuestlineNode_StartQuestline* StartNode = Cast<UQuestlineNode_StartQuestline>(UtilityNode);
	if (!StartNode) return;

	TWeakObjectPtr<UQuestlineNode_StartQuestline> WeakStart = StartNode;
	const FSoftObjectPath NewPath = AssetData.GetSoftObjectPath();

	FQuestNodeSlateHelpers::CommitNodeEditDeferred(GraphNode,
		LOCTEXT("ChangeStartQuestlineGraph", "Change Questline Graph"),
		[WeakStart, NewPath]()
		{
			if (UQuestlineNode_StartQuestline* Start = WeakStart.Get())
			{
				Start->Graph = TSoftObjectPtr<UQuestlineGraph>(NewPath);
			}
		});
}

#undef LOCTEXT_NAMESPACE


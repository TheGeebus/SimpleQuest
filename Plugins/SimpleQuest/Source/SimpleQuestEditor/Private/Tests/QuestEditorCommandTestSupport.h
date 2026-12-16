// SPDX-License-Identifier: MIT
#pragma once

namespace QuestGraphEditingTests
{
	inline TArray<UEdGraphNode_Comment*> Comments(UEdGraph* Graph)
	{
		TArray<UEdGraphNode_Comment*> Result;
		Graph->GetNodesOfClass(Result);
		return Result;
	}

	inline bool HasLink(const UEdGraph* Graph, const FGuid& From, const FGuid& To)
	{
		TArray<UQuestlineNode_Step*> Steps;
		Graph->GetNodesOfClass(Steps);
		for (const auto* Step : Steps)
		{
			if (Step->NodeGuid != From) continue;
			if (const auto* Pin = Step->FindPin(TEXT("Any Outcome")))
			{
				for (const UEdGraphPin* Linked : Pin->LinkedTo)
					if (Linked->PinName == TEXT("Activate") && Linked->GetOwningNode()->NodeGuid == To) return true;
			}
		}
		return false;
	}

	// Dispatch the action from the menu opened by the graph itself. An independently generated
	// menu could contain the right action even if the editor showed the user a different one.
	inline void FocusView(SGraphEditor& View)
	{
		UObject* Owner = View.GetCurrentGraph()->GetOuter();
		GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->FindEditorForAsset(Owner, true);
		FSlateApplication::Get().Tick();
		FSlateApplication::Get().SetKeyboardFocus(View.GetGraphPanel()->AsShared());
	}

	inline bool VisitMenu(SGraphEditor& View, UEdGraphNode* Node, UEdGraphPin* Pin,
		TFunctionRef<bool(const FMultiBox&)> Visit)
	{
		auto* Panel = View.GetGraphPanel();
		Panel->SummonContextMenu(Panel->GetCachedGeometry().LocalToAbsolute(FVector2f(72, 72)), FVector2f(72, 72), Node, Pin, {});
		ON_SCOPE_EXIT { Panel->DismissContextMenu(); };

		TArray<TSharedRef<SWindow>> Windows;
		FSlateApplication::Get().GetAllVisibleWindowsOrdered(Windows);
		TArray<TSharedRef<SWidget>> Widgets(Windows);
		while (!Widgets.IsEmpty())
		{
			const TSharedRef<SWidget> Widget = Widgets.Pop(EAllowShrinking::No);
			if (!Widget->GetVisibility().IsVisible()) continue;
			if (Widget->GetType() == TEXT("SMultiBoxWidget"))
			{
				const auto Box = StaticCastSharedRef<SMultiBoxWidget>(Widget)->GetMultiBox();
				const auto* Menu = Cast<UToolMenu>(Box->GetToolMenu());
				const auto* Context = Menu ? Menu->FindContext<UGraphNodeContextMenuContext>() : nullptr;
				if (Context && Context->Graph == View.GetCurrentGraph() && Context->Node == Node && Context->Pin == Pin)
					return Visit(*Box);
			}
			FChildren* Children = Widget->GetChildren();
			for (int32 Index = 0; Children && Index < Children->Num(); ++Index)
				Widgets.Add(Children->GetChildAt(Index));
		}
		return false;
	}

	inline bool ExecuteSelectionMenu(SGraphEditor& View, UEdGraphNode* Node)
	{
		return VisitMenu(View, Node, nullptr, [](const FMultiBox& Box)
		{
			for (const auto& Block : Box.GetBlocks())
				if (Block->GetExtensionHook() == TEXT("MultiCommentDesc")) return Block->GetDirectActions().Execute();
			return false;
		});
	}

	inline bool Press(SGraphEditor& View, FKey Key, bool bControl = false)
	{
		auto& Slate = FSlateApplication::Get();
		Slate.SetKeyboardFocus(View.GetGraphPanel()->AsShared());
		const FModifierKeysState Mods(false, false, bControl, false, false, false, false, false, false);
		const FKeyEvent Event(Key, Mods, 0, false, 0, 0);
		const bool bHandled = Slate.ProcessKeyDownEvent(Event);
		Slate.ProcessKeyUpEvent(Event);
		return bHandled;
	}

	struct FMenuSnapshot
	{
		TMap<FName, bool> Items;
		TSharedPtr<const FUICommandList> Commands;

		bool Read(SGraphEditor& View, UEdGraphNode* Node, UEdGraphPin* Pin = nullptr)
		{
			return VisitMenu(View, Node, Pin, [this](const FMultiBox& Box)
			{
				const auto* Menu = CastChecked<UToolMenu>(Box.GetToolMenu());
				Menu->Context.GetActionForCommand(FGraphEditorCommands::Get().BreakNodeLinks, Commands);
				for (const auto& Block : Box.GetBlocks())
				{
					if (const auto Info = Block->GetAction())
					{
						const auto List = Block->GetActionList();
						Items.Add(Info->GetCommandName(), List && List->CanExecuteAction(Info.ToSharedRef()));
					}
					else if (!Block->GetExtensionHook().IsNone())
						Items.Add(Block->GetExtensionHook(), Block->GetDirectActions().CanExecute());
				}
				return true;
			});
		}
	};
}

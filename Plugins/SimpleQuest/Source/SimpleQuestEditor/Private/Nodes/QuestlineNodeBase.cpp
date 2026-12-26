// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Nodes/QuestlineNodeBase.h"

#include "Quests/QuestlineGraph.h"
#include "SimpleQuestLog.h"
#include "Types/QuestPinRole.h"
#include "Utilities/QuestlineGraphTraversalPolicy.h"
#include "Utilities/SimpleQuestEditorUtils.h"
#include "Utilities/QuestTagComposer.h"


EQuestPinRole UQuestlineNodeBase::GetPinRole(const UEdGraphPin* Pin) const
{
	if (!Pin) return EQuestPinRole::None;

	const FName PinName = Pin->PinName;
	const FName Cat = Pin->PinType.PinCategory;

	if (Pin->Direction == EGPD_Input)
	{
		if ((PinName == TEXT("Activate") || PinName == TEXT("Enter")) && Cat == TEXT("QuestActivation"))
		{
			return EQuestPinRole::ExecIn;
		}
		if (PinName == TEXT("Deactivate") && Cat == TEXT("QuestDeactivate"))
		{
			return EQuestPinRole::DeactivateIn;
		}
		if (PinName == TEXT("Prerequisites") && Cat == TEXT("QuestPrerequisite"))
		{
			return EQuestPinRole::PrereqIn;
		}
		if (PinName == TEXT("Enter") && Cat == TEXT("QuestPrerequisite"))
		{
			return EQuestPinRole::PrereqIn;
		}
		if (Cat == TEXT("QuestPrerequisite") && PinName.ToString().StartsWith(TEXT("Condition_")))
		{
			return EQuestPinRole::PrereqIn;
		}
	}
	else if (Pin->Direction == EGPD_Output)
	{
		if ((PinName == TEXT("Forward") || PinName == TEXT("Exit"))	&& Cat == TEXT("QuestActivation"))
		{
			return EQuestPinRole::ExecForwardOut;
		}
		if ((PinName == TEXT("Any Outcome") || PinName == TEXT("Entered")) && Cat == TEXT("QuestActivation"))
		{
			return EQuestPinRole::AnyOutcomeOut;
		}
		if (Cat == TEXT("QuestOutcome"))
		{
			return EQuestPinRole::NamedOutcomeOut;
		}
		if (Cat == TEXT("QuestDeactivated"))
		{
			return EQuestPinRole::DeactivatedOut;
		}
		if ((PinName == TEXT("PrereqOut") || PinName == TEXT("Forward") || PinName == TEXT("Exit")) && Cat == TEXT("QuestPrerequisite"))
		{
			return EQuestPinRole::PrereqOut;
		}
	}

	return EQuestPinRole::None;
}

UEdGraphPin* UQuestlineNodeBase::GetPinByRole(EQuestPinRole Role) const
{
	for (UEdGraphPin* Pin : Pins)
	{
		if (GetPinRole(Pin) == Role) return Pin;
	}
	return nullptr;
}

EQuestPinRole UQuestlineNodeBase::GetPinRoleOf(const UEdGraphPin* Pin)
{
	if (!Pin) return EQuestPinRole::None;
	const UQuestlineNodeBase* Base = Cast<const UQuestlineNodeBase>(Pin->GetOwningNode());
	return Base ? Base->GetPinRole(Pin) : EQuestPinRole::None;
}

UEdGraphPin* UQuestlineNodeBase::FindPinByRole(const UEdGraphNode* Node, EQuestPinRole Role)
{
	if (!Node) return nullptr;
	const UQuestlineNodeBase* Base = Cast<const UQuestlineNodeBase>(Node);
	return Base ? Base->GetPinByRole(Role) : nullptr;
}

void UQuestlineNodeBase::GetPinsByRole(EQuestPinRole Role, TArray<UEdGraphPin*>& OutPins) const
{
	for (UEdGraphPin* Pin : Pins)
	{
		if (GetPinRole(Pin) == Role) OutPins.Add(Pin);
	}
}

FText UQuestlineNodeBase::GetPinDisplayName(const UEdGraphPin* Pin) const
{
	if (Pin->PinType.PinCategory == TEXT("QuestOutcome"))
	{
		return FSimpleQuestEditorUtilities::GetOutcomeLabel(Pin->PinName);
	}
	return Super::GetPinDisplayName(Pin);
}
bool UQuestlineNodeBase::HasStalePins() const
{
	for (const UEdGraphPin* Pin : Pins)
	{
		if (Pin->bOrphanedPin) return true;
	}
	return false;
}

void UQuestlineNodeBase::RemoveStalePins()
{
	TArray<UEdGraphPin*> PinsToRemove;
	for (UEdGraphPin* Pin : Pins)
	{
		if (Pin->bOrphanedPin) PinsToRemove.Add(Pin);
	}

	if (PinsToRemove.IsEmpty()) return;

	const FScopedTransaction Transaction(NSLOCTEXT("SimpleQuestEditor", "RemoveStalePins", "Remove Stale Pins"));
	Modify();

	for (UEdGraphPin* Pin : PinsToRemove)
	{
		Pin->BreakAllPinLinks();
		RemovePin(Pin);
	}

	if (UEdGraph* Graph = GetGraph())
	{
		Graph->NotifyGraphChanged();
	}
}

void UQuestlineNodeBase::GetNodeContextMenuActions(UToolMenu* Menu, UGraphNodeContextMenuContext* Context) const
{
	Super::GetNodeContextMenuActions(Menu, Context);

	if (HasStalePins())
	{
		FToolMenuSection& Section = Menu->AddSection(TEXT("StalePins"),
			NSLOCTEXT("SimpleQuestEditor", "StalePinsSection", "Stale Pins"));

		Section.AddMenuEntry(
			TEXT("RemoveStalePins"),
			NSLOCTEXT("SimpleQuestEditor", "RemoveStalePins_Label", "Remove Stale Pins"),
			NSLOCTEXT("SimpleQuestEditor", "RemoveStalePins_Tooltip",
				"Break all connections on orphaned pins and remove them from this node"),
			FSlateIcon(),
			FUIAction(FExecuteAction::CreateLambda([NodePtr = const_cast<UQuestlineNodeBase*>(this)]()
			{
				NodePtr->RemoveStalePins();
			}))
		);
	}
}

void UQuestlineNodeBase::ReconstructNode()
{
	Super::ReconstructNode();

	// Modify() first, so the refresh is one undo step even when an override changes pins without calling it
	Modify();
	const int32 PinsBefore = Pins.Num();
	RefreshPinsFromData();

	// A stale pin stays on the node only to show a wire the node no longer has a pin for. With nothing wired to it, it shows
	// nothing, so refresh removes it. The pin sync leaves pins that are already stale alone, so this is the only place it happens.
	TArray<UEdGraphPin*> UnwiredStalePins;
	for (UEdGraphPin* Pin : Pins)
	{
		if (Pin->bOrphanedPin && Pin->LinkedTo.IsEmpty()) UnwiredStalePins.Add(Pin);
	}
	for (UEdGraphPin* Pin : UnwiredStalePins)
	{
		RemovePin(Pin);
	}

	UE_LOG(LogSimpleQuest, Verbose, TEXT("Refresh: rebuilt the pins of '%s' from its data, %d pins before and %d after "
		"(unwired stale pins removed: %d)."), *GetNodeTitle(ENodeTitleType::ListView).ToString(), PinsBefore, Pins.Num(),
		UnwiredStalePins.Num());
}

void UQuestlineNodeBase::PostEditUndo()
{
	Super::PostEditUndo();

	// Many questline nodes mutate their own Pins array inside a transaction (dynamic outcome pins, condition pins, deactivation
	// pins, etc.). The transaction restores the UPROPERTYs and pin objects atomically, but the graph panel's SGraphPin widgets
	// still reference the pre-undo pin pointers. NotifyGraphChanged prompts the panel to reconstruct its pin widgets so they bind
	// to the restored objects. Hoisted to the base class since this is a near-universal hazard across the node hierarchy - any node
	// with dynamic pins needs it.
	//
	// Only while the graph is still valid, though. When an undo takes back a node and its graph together - the Entry node inside a
	// new Quest node, when that Quest node's placement is undone - the graph comes back the way it was when first constructed:
	// flagged as garbage, with no schema. A graph panel still showing it would crash reading that schema, and nothing is left there
	// to refresh.
	UEdGraph* Graph = GetGraph();
	if (IsValid(Graph))
	{
		Graph->NotifyGraphChanged();
	}
	else if (Graph)
	{
		UE_LOG(LogSimpleQuest, Verbose, TEXT("Undo: node '%s' did not refresh graph '%s', which the undo took away."),
			*GetName(), *Graph->GetName());
	}
}

void UQuestlineNodeBase::PostPlacedNewNode()
{
	Super::PostPlacedNewNode();
	QuestGuid = FGuid::NewGuid();
}

void UQuestlineNodeBase::PostDuplicate(bool bDuplicateForPIE)
{
	Super::PostDuplicate(bDuplicateForPIE);
	// StaticDuplicateObject path, which is how the Content Browser duplicates a whole questline. Ctrl-D and copy-paste go through
	// PostPasteNode instead. Both regenerate to ensure a duplicated node never inherits its source's GUID.
	ReissueQuestGuid();

	// The engine duplicates every node first, then calls this on each in turn, and nothing says when it has reached the last one.
	// So each node, as it gets its new identity, brings along the Entry nodes that name it.
	const UQuestlineGraph* Questline = FQuestlineGraphTraversalPolicy::ResolveContainingAsset(GetGraph());
	if (Questline && Questline->QuestlineEdGraph)
	{
		FSimpleQuestEditorUtilities::FollowCopiedSources(ObjectPtrDecay(Questline->QuestlineEdGraph->Nodes));
	}
}

void UQuestlineNodeBase::PostPasteNode()
{
	Super::PostPasteNode();
	// THE user-facing duplicate path. SGraphEditor's Ctrl-D and copy-paste both go through ExportText/ImportText
	// which instantiates via NewObject and calls PostPasteNode (not PostDuplicate). Without this override, pasted
	// nodes retain the source's QuestGuid, which the compiler rejects as duplicate identity.
	ReissueQuestGuid();

	// A pasted node is a NEW node, not the imported one it was copied from. Keeping the key it was imported under would put
	// two nodes in one graph answering to the same source row, which a data re-import cannot resolve: it would have to guess
	// which copy the row means. Cleared HERE and deliberately NOT in PostDuplicate - that is the StaticDuplicateObject path
	// the Content Browser uses to copy a whole asset, and a duplicated questline should keep its nodes' provenance intact.
	ImportSourceKey.Reset();
}

void UQuestlineNodeBase::ReissueQuestGuid()
{
	CopiedFromGuid = QuestGuid;
	QuestGuid = FGuid::NewGuid();
}

void UQuestlineNodeBase::AutowireNewNode(UEdGraphPin* FromPin)
{
    if (!FromPin) return;
    const UEdGraphSchema* Schema = GetSchema();
    if (!Schema) return;

    // Deactivation-flavored drag source: ensure deactivation pins exist before the role query -
    // they default off and would otherwise be invisible to the walker (same rationale as before,
    // now expressed via category since FromPin belongs to a different node).
    const FName FromCat = FromPin->PinType.PinCategory;
    const bool bDragSourceIsDeactivation =
           FromCat == TEXT("QuestDeactivated")
        || FromCat == TEXT("QuestDeactivate");
    if (bDragSourceIsDeactivation)
    {
        EnsureDeactivationPinsForAutowire();
    }

    const EEdGraphPinDirection DesiredDirection =
        (FromPin->Direction == EGPD_Output) ? EGPD_Input : EGPD_Output;

    // Classify this node's candidate-direction pins into role buckets via the virtual role query.
    TArray<UEdGraphPin*> ExecIns, PrereqIns, DeactivateIns, OtherPins;
    TArray<UEdGraphPin*> ExecForwardOuts, AnyOutcomeOuts, NamedOutcomeOuts, DeactivatedOuts, PrereqOuts;

    for (UEdGraphPin* Pin : Pins)
    {
        if (!Pin || Pin->bHidden) continue;
        if (Pin->Direction != DesiredDirection) continue;

        switch (GetPinRole(Pin))
        {
            case EQuestPinRole::ExecIn:            ExecIns.Add(Pin);          break;
            case EQuestPinRole::PrereqIn:          PrereqIns.Add(Pin);        break;
            case EQuestPinRole::DeactivateIn:      DeactivateIns.Add(Pin);    break;
            case EQuestPinRole::ExecForwardOut:    ExecForwardOuts.Add(Pin);  break;
            case EQuestPinRole::AnyOutcomeOut:     AnyOutcomeOuts.Add(Pin);   break;
            case EQuestPinRole::NamedOutcomeOut:   NamedOutcomeOuts.Add(Pin); break;
            case EQuestPinRole::DeactivatedOut:    DeactivatedOuts.Add(Pin);  break;
            case EQuestPinRole::PrereqOut:         PrereqOuts.Add(Pin);       break;
            default:                               OtherPins.Add(Pin);        break;
        }
    }

    // Among multi-slot prereq inputs (combinator Condition_N), prefer empty slots - the single-wire
    // rule on prereq inputs rejects any new connection to an already-wired pin. Single-slot cases
    // (content's Prerequisites, future Prereq Rule Entry's Enter) sort trivially.
    PrereqIns.Sort([](const UEdGraphPin& A, const UEdGraphPin& B)
    {
        const bool bAEmpty = A.LinkedTo.Num() == 0;
        const bool bBEmpty = B.LinkedTo.Num() == 0;
        if (bAEmpty != bBEmpty) return bAEmpty;
        return A.PinName.LexicalLess(B.PinName);
    });

    // Priority-ordered candidate list by FromPin's category - matches natural semantic pairing.
    TArray<UEdGraphPin*> Candidates;

    if (DesiredDirection == EGPD_Input)
    {
        if (FromCat == TEXT("QuestDeactivated"))
        {
            // Deactivation cascades naturally into Deactivate; Activate is a reasonable fallback.
            Candidates.Append(DeactivateIns);
            Candidates.Append(ExecIns);
            Candidates.Append(PrereqIns);
        }
        else if (FromCat == TEXT("QuestPrerequisite"))
        {
            // Prereq output chains into Prerequisites or another combinator Condition pin.
            Candidates.Append(PrereqIns);
            Candidates.Append(ExecIns);
            Candidates.Append(DeactivateIns);
        }
        else
        {
            // QuestOutcome / QuestActivation - the common case. Activation first.
            Candidates.Append(ExecIns);
            Candidates.Append(PrereqIns);
            Candidates.Append(DeactivateIns);
        }
    }
    else
    {
        if (FromCat == TEXT("QuestDeactivate"))
        {
            // Back-drag from a Deactivate input wants a Deactivated output on the new node.
            Candidates.Append(DeactivatedOuts);
            Candidates.Append(ExecForwardOuts);
            Candidates.Append(AnyOutcomeOuts);
            Candidates.Append(NamedOutcomeOuts);
            Candidates.Append(PrereqOuts);
        }
        else if (FromCat == TEXT("QuestPrerequisite"))
        {
            Candidates.Append(PrereqOuts);
            Candidates.Append(NamedOutcomeOuts);
            Candidates.Append(AnyOutcomeOuts);
            Candidates.Append(ExecForwardOuts);
            Candidates.Append(DeactivatedOuts);
        }
        else
        {
            Candidates.Append(ExecForwardOuts);
            Candidates.Append(AnyOutcomeOuts);
            Candidates.Append(NamedOutcomeOuts);
            Candidates.Append(PrereqOuts);
            Candidates.Append(DeactivatedOuts);
        }
    }

    Candidates.Append(OtherPins);

    // Attempt each candidate; the first one CanCreateConnection accepts wins.
    for (UEdGraphPin* Candidate : Candidates)
    {
        const FPinConnectionResponse R = Schema->CanCreateConnection(FromPin, Candidate);
        const bool bAcceptable =
               R.Response == CONNECT_RESPONSE_MAKE
            || R.Response == CONNECT_RESPONSE_BREAK_OTHERS_A
            || R.Response == CONNECT_RESPONSE_BREAK_OTHERS_B
            || R.Response == CONNECT_RESPONSE_BREAK_OTHERS_AB;
        if (bAcceptable)
        {
            if (Schema->TryCreateConnection(FromPin, Candidate))
            {
                FromPin->GetOwningNode()->NodeConnectionListChanged();
            }
            return;
        }
    }
    // No acceptable candidate - silent no-op. Designer connects manually if needed.
}

void UQuestlineNodeBase::SyncPinsByCategory(EEdGraphPinDirection Direction, FName PinCategory, const TArray<FName>& DesiredPinNames, const TSet<FName>& InsertBeforeCategories)
{
	// Forward call to utility: preserved for backward compatibility
	FSimpleQuestEditorUtilities::SyncPinsByCategory(this, Direction, PinCategory, DesiredPinNames, InsertBeforeCategories);
}


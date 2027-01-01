// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Quests/StartQuestlineNode.h"

#include "SimpleQuestLog.h"
#include "Events/QuestlineStartRequestEvent.h"
#include "Subsystems/SignalSubsystem.h"

void UStartQuestlineNode::ActivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag) const
{
	// Intentionally skips Super - utility nodes do not write Active or publish FQuestStartedEvent. The
	// questline-start request routes through the manager's HandleQuestlineStartRequest, which async-loads the
	// graph and applies Params to what the entry Step is activated with. Single mechanism shared with
	// USimpleQuestBlueprintLibrary::StartQuestline so graph-native and BP-callable paths converge.
	WorkThenForward(Call, 1);
}

void UStartQuestlineNode::DoWork(const FQuestNodeCall& Call, const int32 Index) const
{
	if (!Graph.IsNull())
	{
		if (UGameInstance* GI = Call.GetGame())
		{
			if (USignalSubsystem* Signals = GI->GetSubsystem<USignalSubsystem>())
			{
				Signals->PublishMessage(Tag_Channel_QuestlineStartRequest, FQuestlineStartRequestEvent(Graph, Params));

				UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UStartQuestlineNode: published QuestlineStartRequest for '%s' (CustomData %s)"),
					*Graph.ToString(),
					Params.CustomData.IsValid() ? TEXT("populated") : TEXT("empty"));
			}
		}
	}
	else
	{
		UE_LOG(LogSimpleQuestActivation, Warning, TEXT("UStartQuestlineNode: null Graph reference, skipping publish"));
	}
}
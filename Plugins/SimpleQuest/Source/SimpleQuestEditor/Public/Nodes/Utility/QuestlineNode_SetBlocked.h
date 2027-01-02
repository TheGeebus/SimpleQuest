#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "Nodes/Utility/QuestlineNode_UtilityBase.h"
#include "QuestlineNode_SetBlocked.generated.h"

UCLASS()
class SIMPLEQUESTEDITOR_API UQuestlineNode_SetBlocked : public UQuestlineNode_UtilityBase
{
	GENERATED_BODY()

public:
	virtual FText GetNodeTitle(ENodeTitleType::Type TitleType) const override
	{
		return NSLOCTEXT("SimpleQuestEditor", "SetBlockedTitle", "Set Blocked");
	}

	virtual FText GetAuthoringTagsLabel() const override
	{
		return NSLOCTEXT("SimpleQuestEditor", "SetBlockedLabel", "Tags to Block:");
	}

	virtual const FGameplayTagContainer& GetTargetQuestTags() const override { return TargetQuestTags; }
	virtual void SetTargetQuestTags(const FGameplayTagContainer& NewTags) override { TargetQuestTags = NewTags; }
	virtual FString GetTargetQuestTagsFilterString() const override { return TEXT("SimpleQuest.Questline"); }

	UPROPERTY(EditAnywhere, Category="Blocked", meta=(Categories="SimpleQuest.Questline"))
	FGameplayTagContainer TargetQuestTags;

	/**
	 * When true, also issues a deactivation request for each target quest in addition to blocking it. When false
	 * (default), a target that is already running stays running but makes no progress: until the block is cleared, its trigger
	 * fires, its objective's own input, and its completion are all refused. Either way, nothing can start a Blocked target.
	 * This toggle opts into ending in-flight quests as well. For a Quest, the deactivation reaches as far as the block does: with Block
	 * Inner Graphs on, everything inside the Quest is ended too, as Deactivate Quest does with Deactivate Inner Graphs. With it off, the
	 * Quest's own graph decides, and a Quest with something still running inside is not deactivated.
	 */
	UPROPERTY(EditAnywhere, Category="Blocked", meta=(DisplayName="Also Deactivate Targets"))
	bool bAlsoDeactivateTargets = false;

	/**
	 * Also block every Step and Quest inside each target, at any depth. When false, what is already running inside goes on, but the
	 * target can't start again, and it doesn't complete until the block is cleared. If this node sits inside a Quest that it blocks,
	 * what follows it in that Quest is blocked too. Makes no difference for a Step.
	 */
	UPROPERTY(EditAnywhere, Category="Blocked", meta=(DisplayName="Block Inner Graphs"))
	bool bBlockInnerGraphs = true;
};
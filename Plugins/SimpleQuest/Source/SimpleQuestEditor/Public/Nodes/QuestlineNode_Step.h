#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "Nodes/QuestlineNode_ContentBase.h"
#include "Quests/Types/QuestStepEnums.h"
#include "QuestlineNode_Step.generated.h"

class UQuestObjectiveConfig;
class UQuestObjective;


UCLASS()
class SIMPLEQUESTEDITOR_API UQuestlineNode_Step : public UQuestlineNode_ContentBase
{
	GENERATED_BODY()

public:
	virtual void AllocateOutcomePins() override;
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	void RefreshOutcomePins();
	virtual void RefreshPinsFromData() override { Super::RefreshPinsFromData(); RefreshOutcomePins(); }

	virtual FText GetNodeTitle(ENodeTitleType::Type TitleType) const override;
	virtual FLinearColor GetNodeTitleColor() const override;
	virtual FString GetDefaultNodeBaseName() const override { return TEXT("Step"); }
	
	/** The objective that defines how this step is completed. Required for compilation. */
	UPROPERTY(EditAnywhere, Category = "Step")
	TSoftClassPtr<UQuestObjective> ObjectiveClass;

	/**
	 * Optional typed configuration for this Step's objective - an instance of a UQuestObjectiveConfig subclass, which the
	 * objective loads and casts on activation. This is how one objective class serves many Steps that differ only in
	 * data: the class states the rule, the asset supplies the values. Left empty, the objective sees a null config.
	 */
	UPROPERTY(EditAnywhere, Category = "Step")
	TSoftObjectPtr<UQuestObjectiveConfig> ConfigAsset;

	UPROPERTY(EditAnywhere, Category = "Step")
	TArray<TSoftObjectPtr<AActor>> TargetActors;

	UPROPERTY(EditAnywhere, Category = "Step")
	TSet<TSoftClassPtr<AActor>> TargetClasses;
	
	UPROPERTY(EditAnywhere, Category = "Step")
	int32 NumberOfElements = 0;

	/**
	 * What an unmet prerequisite holds back while this Step runs. Either way, the Step never completes while its
	 * prerequisites are unmet. Gate Progression also refuses input until they hold: Trigger component fires, and whatever the
	 * objective sends through Request Progress.
	 */
	UPROPERTY(EditAnywhere, Category = "Step")
	EPrerequisiteGateMode PrerequisiteGateMode = EPrerequisiteGateMode::GatesProgression;

	/** Transient widget state — preserves expanded/collapsed detail view across widget rebuilds. Not serialized. */
	UPROPERTY(Transient)
	bool bStepDetailExpanded = false;

	UPROPERTY(Transient)
	bool bTargetActorsExpanded = false;

	UPROPERTY(Transient)
	bool bTargetClassesExpanded = false;
};


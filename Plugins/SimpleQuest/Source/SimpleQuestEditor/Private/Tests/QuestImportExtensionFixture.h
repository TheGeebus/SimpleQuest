// SPDX-License-Identifier: MIT
#pragma once
#include "Graph/QuestlineGraphSchema.h"
#include "Nodes/QuestlineNode_Step.h"
#include "QuestImportExtensionFixture.generated.h"

UCLASS(Transient, Hidden, HideDropdown)
class UQuestImportExtensionStep : public UQuestlineNode_Step
{
	GENERATED_BODY()
public:
	static inline bool bTwoInputs = false;
	static inline TFunction<void()> OnWrite;
	virtual void PostEditChangeProperty(FPropertyChangedEvent& Event) override
	{
		if (Event.GetPropertyName() == TEXT("NumberOfElements") && OnWrite) OnWrite();
		Super::PostEditChangeProperty(Event);
	}
	virtual void AllocateDefaultPins() override
	{
		Super::AllocateDefaultPins();
		CreatePin(EGPD_Output, TEXT("QuestPrerequisite"), TEXT("ConditionOut"));
		CreatePin(EGPD_Output, TEXT("ProjectFlow"), TEXT("Go"));
		CreatePin(EGPD_Input, TEXT("ProjectFlow"), TEXT("Receive"));
		if (bTwoInputs) CreatePin(EGPD_Input, TEXT("ProjectFlow"), TEXT("Other"));
	}
};

UCLASS(Transient)
class UQuestImportExtensionSchema : public UQuestlineGraphSchema
{
	GENERATED_BODY()
public:
	virtual const FPinConnectionResponse CanCreateConnection(const UEdGraphPin* A, const UEdGraphPin* B) const override
	{
		if (A && B && A->Direction != B->Direction && A->GetOwningNode() != B->GetOwningNode())
		{
			// Adding a third edge or the same edge twice is invalid. Existing pairs stay valid on recompile.
			const auto* Input = A->Direction == EGPD_Input ? A : B;
			if (Input->LinkedTo.Num() >= 2 || A->LinkedTo.Contains(B))
				return FPinConnectionResponse(CONNECT_RESPONSE_DISALLOW, FText::GetEmpty());
			const auto Type = (A->Direction == EGPD_Input ? A : B)->PinType.PinCategory;
			if (Type == TEXT("QuestPrerequisite") || Type == TEXT("ProjectFlow"))
				return FPinConnectionResponse(CONNECT_RESPONSE_MAKE, FText::GetEmpty());
		}
		return Super::CanCreateConnection(A,B);
	}
};

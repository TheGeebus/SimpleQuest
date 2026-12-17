// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "SimpleQuestEditorVisualSettings.generated.h"


/**
 * Editor Preferences page for the SimpleQuest plugin's editor-time visual palette — wire colors, pin colors, node title
 * colors, and debug-highlight colors used by the Questline graph editor. Per-developer (saved to the user's local
 * EditorPerProjectUserSettings.ini, not source-controlled); class-header defaults are the canonical palette that ships
 * with the plugin. Lives in Editor Preferences rather than Project Settings because these knobs aren't meant for adopter
 * tweaking — the palette is a categorization vocabulary the plugin standardizes on. 
 */
UCLASS(config=EditorPerProjectUserSettings, meta=(DisplayName="Simple Quest Visuals"))
class SIMPLEQUESTEDITOR_API USimpleQuestEditorVisualSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	virtual FName GetContainerName() const override { return FName("Editor"); }
	virtual FName GetCategoryName() const override { return FName("Plugins"); }

	// ----- Wires -----

	UPROPERTY(Config, EditAnywhere, Category="Wires")
	FLinearColor ActivationWireColor = FLinearColor::White;

	UPROPERTY(Config, EditAnywhere, Category="Wires")
	FLinearColor PrerequisiteWireColor = FLinearColor(0.603212f, 0.128689f, 0.651406f);

	UPROPERTY(Config, EditAnywhere, Category="Wires")
	FLinearColor OutcomeWireColor = FLinearColor(1.000000f, 0.734210f, 0.061106f);

	UPROPERTY(Config, EditAnywhere, Category="Wires")
	FLinearColor DeactivationWireColor = FLinearColor(0.900000f, 0.176436f, 0.095931f);

	UPROPERTY(Config, EditAnywhere, Category="Wires")
	FLinearColor StaleWireColor = FLinearColor(1.f, 0.f, 0.f);

	// ----- Pins -----

	UPROPERTY(Config, EditAnywhere, Category="Pins")
	FLinearColor DefaultPinColor = FLinearColor::White;

	// ----- Nodes -----

	UPROPERTY(Config, EditAnywhere, Category="Nodes")
	FLinearColor EntryNodeColor = FLinearColor(0.700000f, 0.058333f, 0.000000f);

	UPROPERTY(Config, EditAnywhere, Category="Nodes")
	FLinearColor ExitNodeActiveColor = FLinearColor(1.000000f, 0.656599f, 0.000000f);

	UPROPERTY(Config, EditAnywhere, Category="Nodes")
	FLinearColor ExitNodeInactiveColor = FLinearColor(0.6f, 0.6f, 0.6f);

	UPROPERTY(Config, EditAnywhere, Category="Nodes")
	FLinearColor QuestNodeColor = FLinearColor(0.114586f, 0.069608f, 0.700000f);

	UPROPERTY(Config, EditAnywhere, Category="Nodes")
	FLinearColor StepNodeColor = FLinearColor(0.036534f, 0.135833f, 0.350000f);

	UPROPERTY(Config, EditAnywhere, Category="Nodes")
	FLinearColor LinkedQuestlineGraphNodeColor = FLinearColor(0.000000f, 0.772680f, 0.900000f);

	UPROPERTY(Config, EditAnywhere, Category="Nodes")
	FLinearColor ActivateGroupNodeColor = FLinearColor(0.090496f, 0.900000f, 0.011218f);

	UPROPERTY(Config, EditAnywhere, Category="Nodes")
	FLinearColor PrerequisiteGroupNodeColor = FLinearColor(0.65f, 0.05f, 0.65f);

	UPROPERTY(Config, EditAnywhere, Category="Nodes")
	FLinearColor UtilityNodeColor = FLinearColor(0.588542f, 0.129960f, 0.000000f);

	// ----- Debug Highlights -----

	UPROPERTY(Config, EditAnywhere, Category="Debug Highlights")
	FLinearColor ExaminerGroupSetterColor = FLinearColor(0.85f, 0.65f, 0.15f);

	UPROPERTY(Config, EditAnywhere, Category="Debug Highlights")
	FLinearColor ExaminerGroupGetterColor = FLinearColor(0.25f, 0.60f, 0.90f);

	UPROPERTY(Config, EditAnywhere, Category="Debug Highlights")
	FLinearColor HoverHighlightColor = FLinearColor(0.3f, 0.95f, 0.95f);
};

/**
 * COLOR MACRO DEFINITIONS
 */

// ---- Wire colors ----
#define SQ_ED_WIRE_ACTIVATION		(GetDefault<USimpleQuestEditorVisualSettings>()->ActivationWireColor)
#define SQ_ED_WIRE_PREREQUISITE		(GetDefault<USimpleQuestEditorVisualSettings>()->PrerequisiteWireColor)
#define SQ_ED_WIRE_OUTCOME			(GetDefault<USimpleQuestEditorVisualSettings>()->OutcomeWireColor)
#define SQ_ED_WIRE_DEACTIVATION		(GetDefault<USimpleQuestEditorVisualSettings>()->DeactivationWireColor)
#define SQ_ED_WIRE_STALE			(GetDefault<USimpleQuestEditorVisualSettings>()->StaleWireColor)

// ---- Pin colors ----
#define SQ_ED_PIN_DEFAULT			(GetDefault<USimpleQuestEditorVisualSettings>()->DefaultPinColor)

// ---- Node title colors ----
#define SQ_ED_NODE_ENTRY			(GetDefault<USimpleQuestEditorVisualSettings>()->EntryNodeColor)
#define SQ_ED_NODE_EXIT_ACTIVE		(GetDefault<USimpleQuestEditorVisualSettings>()->ExitNodeActiveColor)
#define SQ_ED_NODE_EXIT_INACTIVE	(GetDefault<USimpleQuestEditorVisualSettings>()->ExitNodeInactiveColor)
#define SQ_ED_NODE_QUEST			(GetDefault<USimpleQuestEditorVisualSettings>()->QuestNodeColor)
#define SQ_ED_NODE_STEP				(GetDefault<USimpleQuestEditorVisualSettings>()->StepNodeColor)
#define SQ_ED_NODE_LINKED			(GetDefault<USimpleQuestEditorVisualSettings>()->LinkedQuestlineGraphNodeColor)
#define SQ_ED_NODE_ACTIVATE_GROUP   (GetDefault<USimpleQuestEditorVisualSettings>()->ActivateGroupNodeColor)
#define SQ_ED_NODE_PREREQ_GROUP		(GetDefault<USimpleQuestEditorVisualSettings>()->PrerequisiteGroupNodeColor)
#define SQ_ED_NODE_UTILITY			(GetDefault<USimpleQuestEditorVisualSettings>()->UtilityNodeColor)

// ---- Group Examiner ----
#define SQ_ED_EXAMINER_GROUP_SETTER (GetDefault<USimpleQuestEditorVisualSettings>()->ExaminerGroupSetterColor)
#define SQ_ED_EXAMINER_GROUP_GETTER (GetDefault<USimpleQuestEditorVisualSettings>()->ExaminerGroupGetterColor)

#define SQ_ED_HOVER_HIGHLIGHT       (GetDefault<USimpleQuestEditorVisualSettings>()->HoverHighlightColor)


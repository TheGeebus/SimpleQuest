// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetRegistry/AssetRegistryModule.h"
#include "ContentBrowserModule.h"
#include "Editor.h"
#include "Engine/Blueprint.h"
#include "Framework/Application/SlateApplication.h"
#include "Graph/QuestlineGraphSchema.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "IContentBrowserSingleton.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Logging/TokenizedMessage.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Nodes/QuestlineNode_Step.h"
#include "Nodes/Slate/SGraphNode_QuestlineStep.h"
#include "Objectives/CountingQuestObjective.h"
#include "Quests/QuestlineGraph.h"
#include "SourceCodeNavigation.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Tests/QuestGraphFixture.h"
#include "Utilities/QuestlineGraphCompiler.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"
#include "Widgets/Input/SHyperlink.h"
#include "Widgets/SToolTip.h"
#include "Widgets/SWindow.h"

namespace QuestObjectiveReferenceTests
{
	constexpr auto Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	IContentBrowserSingleton& Browser()
	{
		return FModuleManager::LoadModuleChecked<FContentBrowserModule>("ContentBrowser").Get();
	}

	struct FFixture
	{
		TStrongObjectPtr<UQuestlineGraph> Graph{ NewObject<UQuestlineGraph>(GetTransientPackage()) };
		TStrongObjectPtr<UBlueprint> Blueprint;
		FString BlueprintFilename;
		UQuestlineNode_Step* Step = nullptr;
		TSharedPtr<SWindow> BrowserWindow;
		IConsoleVariable* SkipWidgetDrawing = nullptr;
		int32 PreviousSkipWidgetDrawing = 0;
		EConsoleVariableFlags SkipWidgetDrawingPriority = ECVF_SetByCode;

		FFixture()
		{
			UEdGraph* EdGraph = NewObject<UEdGraph>(Graph.Get());
			Graph->QuestlineEdGraph = EdGraph;
			EdGraph->Schema = UQuestlineGraphSchema::StaticClass();
			Step = NewObject<UQuestlineNode_Step>(EdGraph, NAME_None, RF_Transactional);
			Step->CreateNewGuid();
			Step->ObjectiveClass = UCountingQuestObjective::StaticClass();
			Step->AllocateDefaultPins();
			EdGraph->AddNode(Step, false, false);
		}

		bool OpenBrowser()
		{
			// The asset view applies pending selections in its Slate tick, including under NullRHI.
			SkipWidgetDrawing = IConsoleManager::Get().FindConsoleVariable(TEXT("Slate.SkipWidgetDrawingInHeadlessMode"));
			if (SkipWidgetDrawing)
			{
				PreviousSkipWidgetDrawing = SkipWidgetDrawing->GetInt();
				SkipWidgetDrawingPriority = static_cast<EConsoleVariableFlags>(SkipWidgetDrawing->GetFlags() & ECVF_SetByMask);
				SkipWidgetDrawing->Set(0, SkipWidgetDrawingPriority);
			}
			static const FName InstanceName(TEXT("SimpleQuestObjectiveReferenceAutomation"));
			const FContentBrowserConfig Config;
			BrowserWindow = SNew(SWindow).ClientSize(FVector2D(720, 480))
				[Browser().CreateContentBrowser(InstanceName, nullptr, &Config)];
			FSlateApplication::Get().AddWindow(BrowserWindow.ToSharedRef());
			return Browser().SetPrimaryContentBrowser(InstanceName);
		}

		bool CreateBlueprint(bool bAbstract)
		{
			const FString PackageName = TEXT("/Game/SimpleQuestAutomation/") + FGuid::NewGuid().ToString() + TEXT("/BP_Objective");
			UPackage* Package = CreatePackage(*PackageName);
			Blueprint.Reset(FKismetEditorUtilities::CreateBlueprint(
				UCountingQuestObjective::StaticClass(), Package, TEXT("BP_Objective"), BPTYPE_Normal));
			if (!Blueprint.IsValid()) return false;

			Blueprint->bGenerateAbstractClass = bAbstract;
			FKismetEditorUtilities::CompileBlueprint(Blueprint.Get());
			if (!Blueprint->GeneratedClass) return false;

			BlueprintFilename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(BlueprintFilename), true);
			FAssetRegistryModule::AssetCreated(Blueprint.Get());
			FSavePackageArgs SaveArgs;
			SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
			if (!UPackage::SavePackage(Package, Blueprint.Get(), *BlueprintFilename, SaveArgs)) return false;
			FAssetRegistryModule::GetRegistry().ScanFilesSynchronous({ BlueprintFilename }, true);
			Package->SetDirtyFlag(false);
			return true;
		}

		~FFixture()
		{
			if (BrowserWindow) BrowserWindow->RequestDestroyWindow();
			if (SkipWidgetDrawing)
				SkipWidgetDrawing->Set(PreviousSkipWidgetDrawing, SkipWidgetDrawingPriority);
			if (Blueprint.IsValid())
			{
				FAssetRegistryModule::AssetDeleted(Blueprint.Get());
				Blueprint->GetOutermost()->SetDirtyFlag(false);
				Blueprint->ClearFlags(RF_Public | RF_Standalone);
			}
			if (!BlueprintFilename.IsEmpty())
			{
				IFileManager::Get().Delete(*BlueprintFilename);
				IFileManager::Get().DeleteDirectory(*FPaths::GetPath(BlueprintFilename));
			}
		}
	};

	TSharedPtr<SWidget> FindVisibleWidget(const TSharedRef<SWidget>& Root, TFunctionRef<bool(SWidget&)> Matches)
	{
		if (!Root->GetVisibility().IsVisible()) return nullptr;
		if (Matches(*Root)) return Root;
		if (FChildren* Children = Root->GetChildren())
		{
			for (int32 Index = 0; Index < Children->Num(); ++Index)
			{
				if (TSharedPtr<SWidget> Match = FindVisibleWidget(Children->GetChildAt(Index), Matches))
					return Match;
			}
		}
		return nullptr;
	}

	bool ClickPropertyButton(UQuestlineNode_Step* Step, const TCHAR* TooltipKey)
	{
		const TSharedRef<SGraphNode_QuestlineStep> Node = SNew(SGraphNode_QuestlineStep, Step);
		const TSharedPtr<SWidget> ButtonContainer = FindVisibleWidget(Node, [TooltipKey](SWidget& Widget)
		{
			const TSharedPtr<IToolTip> ToolTip = Widget.GetToolTip();
			if (!ToolTip || ToolTip->AsWidget()->GetType() != TEXT("SToolTip")) return false;
			const auto TextKey = FTextInspector::GetKey(StaticCastSharedRef<SToolTip>(ToolTip->AsWidget())->GetTextTooltip());
			return TextKey.IsSet() && TextKey.GetValue() == TooltipKey;
		});
		if (!ButtonContainer || !ButtonContainer->IsEnabled()) return false;

		const TSharedPtr<SWidget> Button = FindVisibleWidget(ButtonContainer.ToSharedRef(), [](SWidget& Widget)
		{
			return Widget.GetType() == TEXT("SButton");
		});
		if (!Button) return false;
		StaticCastSharedPtr<SButton>(Button)->SimulateClick();
		return true;
	}

	void WithSelection(FAutomationTestBase& Test, UObject* Expected, TFunction<void()> OnSelected)
	{
		// Content Browser selects its pending item after the asset view refreshes.
		const FSoftObjectPath ExpectedPath(Expected);
		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand(
			[&Test, ExpectedPath, OnSelected = MoveTemp(OnSelected), Deadline = 0.0]() mutable
			{
				if (Deadline == 0.0) Deadline = FPlatformTime::Seconds() + 6.0;
				TArray<FAssetData> Selected;
				Browser().GetSelectedAssets(Selected);
				if (Selected.Num() == 1 && Selected[0].GetSoftObjectPath() == ExpectedPath)
				{
					OnSelected();
					return true;
				}
				if (FPlatformTime::Seconds() < Deadline) return false;

				Test.AddError(FString::Printf(TEXT("Content Browser did not select %s (path %s, %d selected)"),
					*ExpectedPath.ToString(), *Browser().GetCurrentPath().GetVirtualPathString(), Selected.Num()));
				return true;
			}));
	}
}

// REQ-NARRATIVE-GRAPH-EDITING. Drive the controls on the step and observe the editor's actual selection.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestObjectiveFind, "SimpleQuest.GraphEditor.ObjectiveReference.Find", QuestObjectiveReferenceTests::Flags)
bool FQuestObjectiveFind::RunTest(const FString&)
{
	using namespace QuestObjectiveReferenceTests;
	const auto Fixture = MakeShared<FFixture>();
	if (!TestTrue(TEXT("Concrete Objective Blueprint compiled"), Fixture->CreateBlueprint(false))) return false;
	if (!TestTrue(TEXT("Open a Content Browser for the test"), Fixture->OpenBrowser())) return false;

	Fixture->Step->ObjectiveClass = Fixture->Blueprint->GeneratedClass;
	if (!TestTrue(TEXT("Click the Objective Find button"), ClickPropertyButton(Fixture->Step, TEXT("BrowseObjective")))) return false;

	WithSelection(*this, Fixture->Blueprint.Get(), [this, Fixture]()
	{
		// With the Blueprint selected, the native result cannot pass due to a pre-existing selection.
		UClass* Native = UCountingQuestObjective::StaticClass();
		Fixture->Step->ObjectiveClass = Native;
		if (TestTrue(TEXT("Click Find on the native Objective"), ClickPropertyButton(Fixture->Step, TEXT("BrowseObjective"))))
		{
			WithSelection(*this, Native, [Fixture]() {});
		}
	});
	return true;
}

// REQ-NARRATIVE-GRAPH-EDITING. The Content Browser shortcut must honor the picker restriction on abstract classes.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestObjectiveUseSelection, "SimpleQuest.GraphEditor.ObjectiveReference.RejectAbstractSelection", QuestObjectiveReferenceTests::Flags)
bool FQuestObjectiveUseSelection::RunTest(const FString&)
{
	using namespace QuestObjectiveReferenceTests;
	const auto Fixture = MakeShared<FFixture>();
	if (!TestTrue(TEXT("Abstract Objective Blueprint compiled"), Fixture->CreateBlueprint(true))) return false;
	if (!TestTrue(TEXT("Fixture is abstract"), Fixture->Blueprint->GeneratedClass->HasAnyClassFlags(CLASS_Abstract))) return false;
	if (!TestTrue(TEXT("Open a Content Browser for the test"), Fixture->OpenBrowser())) return false;

	GEditor->SyncBrowserToObject(Fixture->Blueprint.Get());
	WithSelection(*this, Fixture->Blueprint.Get(), [this, Fixture]()
	{
		if (!TestTrue(TEXT("Click Use Selected with the abstract Blueprint selected"),
			ClickPropertyButton(Fixture->Step, TEXT("UseSelectedObjective")))) return;

		// Assignment through this button is deferred to the next editor tick.
		ADD_LATENT_AUTOMATION_COMMAND(FDelayedFunctionLatentCommand([this, Fixture]()
		{
			TestEqual(TEXT("The step keeps its concrete Objective"), Fixture->Step->ObjectiveClass.Get(),
				static_cast<UClass*>(UCountingQuestObjective::StaticClass()));
		}, 0.25f));
	});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestObjectiveAssignAndOpen, "SimpleQuest.GraphEditor.ObjectiveReference.AssignAndOpen", QuestObjectiveReferenceTests::Flags)
bool FQuestObjectiveAssignAndOpen::RunTest(const FString&)
{
	using namespace QuestObjectiveReferenceTests;
	const auto Fixture = MakeShared<FFixture>();
	if (!TestTrue(TEXT("Create a concrete Blueprint and open browser"), Fixture->CreateBlueprint(false) && Fixture->OpenBrowser())) return false;
	GEditor->SyncBrowserToObject(Fixture->Blueprint.Get());
	WithSelection(*this, Fixture->Blueprint.Get(), [this, Fixture]()
	{
		if (!TestTrue(TEXT("Use Selected for a concrete Blueprint"),
			ClickPropertyButton(Fixture->Step, TEXT("UseSelectedObjective")))) return;
		ADD_LATENT_AUTOMATION_COMMAND(FDelayedFunctionLatentCommand([this, Fixture]()
		{
			const auto* Native = UCountingQuestObjective::StaticClass();
			TestEqual(TEXT("Use Selected changes the live node to the selected Blueprint"),
				Fixture->Step->ObjectiveClass.Get(), Fixture->Blueprint->GeneratedClass.Get());
			const auto Widget = SNew(SGraphNode_QuestlineStep, Fixture->Step);
			const auto Link = FindVisibleWidget(Widget, [](SWidget& Widget)
			{
				return Widget.GetType() == TEXT("SHyperlink");
			});
			if (TestTrue(TEXT("Blueprint definition link exists"), Link.IsValid()))
			{
				StaticCastSharedPtr<SHyperlink>(Link)->SimulateClick();
				auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
				TestNotNull(TEXT("Editor opens the assigned Blueprint"), Editors->FindEditorForAsset(Fixture->Blueprint.Get(), false));
				Editors->CloseAllEditorsForAsset(Fixture->Blueprint.Get());
			}
			TestTrue(TEXT("Undo Objective change"), GEditor->UndoTransaction());
			TestTrue(TEXT("Undo restores native Objective"), Fixture->Step->ObjectiveClass.Get() == Native);
		}, 0.25f));
	});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestMissingObjective, "SimpleQuest.GraphEditor.ObjectiveReference.MissingClassFailsCompile", QuestObjectiveReferenceTests::Flags)
bool FQuestMissingObjective::RunTest(const FString&)
{
	QuestTestFixtures::FCompileFixture Fixture(TEXT("/Temp/Automation/SimpleQuest/QL_MissingObjective"));
	if (!TestTrue(TEXT("Compile fixture exists"), Fixture.IsValid())) return false;
	TArray<UQuestlineNode_Step*> Steps;
	Fixture.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	if (!TestEqual(TEXT("Fixture has two steps"), Steps.Num(), 2)) return false;
	const TCHAR* Missing = TEXT("/Game/SimpleQuestAutomation/MissingObjective.MissingObjective_C");
	Steps[0]->ObjectiveClass = TSoftClassPtr<UQuestObjective>(FSoftObjectPath(Missing));
	AddExpectedError(TEXT("cannot use Objective Class"), EAutomationExpectedErrorFlags::Contains, 1);
	FQuestlineGraphCompiler Compiler;
	TestFalse(TEXT("A missing class fails compilation"), Compiler.Compile(Fixture.Graph));
	TestTrue(TEXT("Diagnostic names the affected step and missing class"), Compiler.GetMessages().ContainsByPredicate(
		[Missing](const TSharedRef<FTokenizedMessage>& Message)
		{
			const FString Text = Message->ToText().ToString();
			return Message->GetSeverity() == EMessageSeverity::Error && Text.Contains(TEXT("First")) && Text.Contains(Missing);
		}));
	return true;
}

// REQ-NARRATIVE-GRAPH-EDITING. Observe the engine's navigation handler without starting an external editor.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestObjectiveDefinition, "SimpleQuest.GraphEditor.ObjectiveReference.OpenNativeDefinition", QuestObjectiveReferenceTests::Flags)
bool FQuestObjectiveDefinition::RunTest(const FString&)
{
	using namespace QuestObjectiveReferenceTests;
	struct FNavigationHandler : ISourceCodeNavigationHandler
	{
		const UClass* OpenedClass = nullptr;

		bool CanNavigateToClass(const UClass* Class) override { return Class == UCountingQuestObjective::StaticClass(); }
		bool NavigateToClass(const UClass* Class) override
		{
			if (!CanNavigateToClass(Class)) return false;
			OpenedClass = Class;
			return true;
		}
	};

	FFixture Fixture;
	FNavigationHandler Handler;
	FSourceCodeNavigation::AddNavigationHandler(&Handler);
	ON_SCOPE_EXIT { FSourceCodeNavigation::RemoveNavigationHandler(&Handler); };

	const auto Node = SNew(SGraphNode_QuestlineStep, Fixture.Step);
	const auto Link = FindVisibleWidget(Node, [](SWidget& Widget)
	{
		return Widget.GetType() == TEXT("SHyperlink");
	});
	if (!TestTrue(TEXT("Native Objective has a visible source link"), Link.IsValid())) return false;
	StaticCastSharedPtr<SHyperlink>(Link)->SimulateClick();
	TestEqual(TEXT("Unreal receives the assigned Objective class"), Handler.OpenedClass,
		static_cast<const UClass*>(UCountingQuestObjective::StaticClass()));
	return true;
}

#endif

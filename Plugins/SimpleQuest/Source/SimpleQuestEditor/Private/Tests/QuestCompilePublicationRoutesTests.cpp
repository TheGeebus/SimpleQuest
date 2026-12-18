// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Tests/QuestGraphFixture.h"
#include "Tests/QuestOperationTestObjects.h"
#include "Tests/QuestPlacementFixture.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "Utilities/QuestTagComposer.h"
#include "Subsystems/QuestManagerSubsystem.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Framework/Commands/GenericCommands.h"
#include "Framework/Commands/InputBindingManager.h"
#include "GraphEditorActions.h"
#include "Nodes/Groups/QuestlineNode_ActivationGroupEntry.h"
#include "Nodes/Groups/QuestlineNode_ActivationGroupExit.h"
#include "HAL/PlatformApplicationMisc.h"
#include "K2Node_IfThenElse.h"
#include "NativeGameplayTags.h"
#include "Resolver/JsonQuestDataFormat.h"
#include "Resolver/QuestBundleTransforms.h"
#include "Resolver/QuestImportOperations.h"
#include "Resolver/QuestInPlacePlan.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/EngineVersionComparison.h"
#include "Nodes/QuestlineNode_Quest.h"
#include "Nodes/QuestlineNode_Entry.h"
#include "Nodes/Utility/QuestlineNode_AddFact.h"
#include "Nodes/Utility/QuestlineNode_PrereqGate.h"
#include "Nodes/QuestlineNode_Exit.h"
#include "Nodes/QuestlineNode_LinkedQuestline.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteAnd.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteFactTag.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteOr.h"
#include "Algo/AllOf.h"
#include "Algo/Reverse.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetToolsModule.h"
#include "IAssetTools.h"
#include "BlueprintFunctionLibs/SimpleQuestBlueprintLibrary.h"
#include "QuestRuntimeFixture.h"
#include "DetailLayoutBuilder.h"
#include "EdGraphNode_Comment.h"
#include "Editor.h"
#include "TimerManager.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/MultiBox/MultiBox.h"
#include "GraphEditor.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "IDetailCustomization.h"
#include "IDetailsView.h"
#include "Layout/Children.h"
#include "PropertyEditorModule.h"
#include "PropertyHandle.h"
#include "Quests/Types/SimpleQuestSaveSnapshot.h"
#include "SGraphPanel.h"
#include "SGraphNode.h"
#include "SGraphPin.h"
#include "ScopedTransaction.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Events/QuestGiverRegisteredEvent.h"
#include "Quests/Types/QuestAdvancementHold.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Subsystems/SignalSubsystem.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "ToolMenu.h"
#include "ToolMenus.h"
#include "Toolkit/QuestlineGraphEditor.h"
#include "Toolkit/QuestlineGraphPanel.h"
#include "Graph/QuestlineGraphSchema.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/SWindow.h"
#include "ConnectionDrawingPolicy.h"
#include "Rendering/DrawElements.h"
#include "UObject/Linker.h"
#include "UObject/LinkerInstancingContext.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/StructOnScope.h"
#include "Quests/Quest.h"
#include "Utilities/QuestlineGraphCompiler.h"
#include "Utilities/QuestLifecycleQuery.h"
#include "Utilities/ScopedFixtureGameplayTags.h"

#include "Tests/QuestGraphCreationTestSupport.h"
#include "Tests/QuestEditorCommandTestSupport.h"
#include "Tests/QuestEntryExportTestSupport.h"
#include "Tests/QuestEntryPlayTestSupport.h"
#include "Tests/QuestEntryEditorSupport.h"
#include "Tests/QuestEntryScenarioSupport.h"
namespace QuestEntryTests
{
struct FEditorScenario : FEntryGraph
{
	using FEntryGraph::FEntryGraph;

	bool Check()
	{
		const bool bApply = Mode == ECase::ApplyFree || Mode == ECase::ApplyWired || Mode == ECase::ApplyAmbiguousCreate;
		const bool bAmbiguousCreate = Mode == ECase::ApplyAmbiguousCreate;
		const bool bEntered = Mode == ECase::EnteredRoundTrip;
		const bool bThroughForward = Mode == ECase::LinkedPlacementsThroughForward;
		const bool bLegacyDeactivation = Mode == ECase::DeactivatedLegacy;
		const bool bDeactivated = Mode == ECase::DeactivatedOutput || Mode == ECase::DeactivatedLegacy || Mode == ECase::UnavailableWireDestination;
		const bool bUnavailableDestination = Mode == ECase::UnavailableWireDestination;
		const bool bOutcomeToDeactivate = Mode == ECase::OutcomeToDeactivate;
		if (bEntered)
		{
			auto* Ordinary = AddCountingStep(TEXT("Ordinary"));
			auto** Entered = Entry->Pins.FindByPredicate([](const UEdGraphPin* Pin)
			{
				return Pin && Pin->Direction == EGPD_Output && Pin->PinType.PinCategory == TEXT("QuestActivation")
					&& Pin->PinName == TEXT("Entered");
			});
			if (!Verify.TestTrue(TEXT("Author a separate ordinary Entered route"),
				Entered && Inner->GetSchema()->TryCreateConnection(*Entered, Ordinary->FindPinChecked(TEXT("Activate"))))) return false;
		}

		const bool bDetails = Mode == ECase::DetailsExposure;
		if ((bDetails || bApply || bEntered || bDeactivated) && !Verify.TestTrue(TEXT("Hide the second signal before wiring the single visible pin"),
			SetEntryExposure(*Entry, Second->QuestGuid, false))) return false;
		const bool bMove = Mode == ECase::ExternalSourceMoved;
		const FString ExternalFolder = FPackageName::GetLongPackagePath(PackageName);
		const FSoftObjectPath OriginalSource(ExternalFolder + TEXT("/External.External"));
		const FSoftObjectPath MovedSource(ExternalFolder + TEXT("/Moved.Moved"));
		if (bMove)
		{
			auto* Signal = Entry->IncomingSignals.FindByPredicate([&](const FIncomingSignalPinSpec& Spec)
			{
				return Spec.SourceNodeGuid == First->QuestGuid;
			});
			if (!Verify.TestNotNull(TEXT("The linked reference can be represented as a soft path"), Signal)) return false;
			Signal->ParentAsset = OriginalSource;
			Entry->RefreshOutcomePins();
		}
		OriginalPin = PinFor(*First);
		if (!Connect()) return false;
		const FGuid Original = OriginalPin->PinId;
		const auto CheckWire = [&, this](bool bLive)
		{
			const auto* Input = Target->FindPinChecked(TEXT("Activate"));
			const auto* Output = Input->LinkedTo.Num() == 1 ? Input->LinkedTo[0] : nullptr;
			return Verify.TestTrue(TEXT("The same pin keeps both ends of the original wire and the expected active state"),
				Output && Output->PinId == Original && Output->bOrphanedPin == !bLive && Output->LinkedTo.Contains(Input));
		};
		if (bMove)
		{
			FAssetToolsModule::GetModule().Get().RenameReferencingSoftObjectPaths({Fixture.Package}, {{OriginalSource, MovedSource}});
			Verify.TestTrue(TEXT("Unreal updated the soft reference in the signal"), Entry->IncomingSignals.ContainsByPredicate([&](const auto& Spec)
			{
				return Spec.ParentAsset == MovedSource && Spec.SourceNodeGuid == First->QuestGuid;
			}));
			Entry->RefreshOutcomePins();
			CheckWire(true);
			if (!Verify.TestTrue(TEXT("The updated source still owns the original route"), PinFor(*First)
				&& PinFor(*First)->LinkedTo.Contains(TargetInput))) return false;

			const auto* MovedSignal = Entry->IncomingSignals.FindByPredicate([&](const auto& Spec)
			{
				return Spec.ParentAsset == MovedSource && Spec.SourceNodeGuid == First->QuestGuid;
			});
			if (!Verify.TestNotNull(TEXT("Find the moved signal"), MovedSignal)) return false;
			FIncomingSignalPinSpec ReusedSignal = *MovedSignal;
			ReusedSignal.ParentAsset = OriginalSource;
			ReusedSignal.PersistentPinGuid.Invalidate();
			ReusedSignal.CachedSourceLabel = TEXT("ReimportedSource");
			Entry->IncomingSignals.Add(MoveTemp(ReusedSignal));
			Entry->RefreshOutcomePins();
			const auto* ReusedPin = Entry->FindActiveOutcomePin(Entry->IncomingSignals.Last());
			Verify.TestTrue(TEXT("Reusing the old asset path creates a separate unwired pin"),
				ReusedPin && ReusedPin->PinId != Original && ReusedPin->LinkedTo.IsEmpty());
			return CheckWire(true);
		}

		auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
		const FString Filename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
		FAssetRegistryModule::AssetCreated(Fixture.Graph);
		ON_SCOPE_EXIT
		{
			Editors->CloseAllEditorsForAsset(Fixture.Graph);
			ResetLoaders(Fixture.Package);
			FAssetRegistryModule::PackageDeleted(Fixture.Package);
			IFileManager::Get().Delete(*Filename);
			IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename));
		};
		auto SaveAndPlay = [&, this](bool bFirstCanReachTarget)
		{
			if (!Editors->OpenEditorForAsset(Fixture.Graph)) return false;
			auto* Toolkit = Editors->FindEditorForAsset(Fixture.Graph, false);
			const auto Save = FInputBindingManager::Get().FindCommandInContext(TEXT("AssetEditor"), TEXT("SaveAsset"));
			const TGuardValue<bool> Unattended(GIsRunningUnattendedScript, true);
			if (!Verify.TestTrue(TEXT("Save from the quest editor"), Toolkit && Save
				&& static_cast<FQuestlineGraphEditor*>(Toolkit)->GetToolkitCommands()->TryExecuteAction(Save.ToSharedRef()))) return false;
			Editors->CloseAllEditorsForAsset(Fixture.Graph);

			UPackage* ReadPackage = CreatePackage(*NewPackageName());
			FLinkerInstancingContext Instancing;
			Instancing.AddPackageMapping(Fixture.Package->GetFName(), ReadPackage->GetFName());
			UPackage* Loaded = LoadPackage(ReadPackage, *PackageName, LOAD_None, nullptr, &Instancing);
			auto* Reopened = Loaded ? FindObjectFast<UQuestlineGraph>(Loaded, Fixture.Graph->GetFName()) : nullptr;
			if (!Verify.TestTrue(TEXT("Read an independent copy from disk"), Reopened && Reopened != Fixture.Graph)) return false;
			ON_SCOPE_EXIT
			{
				ResetLoaders(ReadPackage);
				FAssetRegistryModule::PackageDeleted(ReadPackage);
				Reopened->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_DoNotDirty | REN_NonTransactional);
			};
			if (bApply)
			{
				TArray<UQuestlineNode_Quest*> Quests;
				Reopened->QuestlineEdGraph->GetNodesOfClass(Quests);
				auto** ImportedReceiver = Quests.FindByPredicate([this](const UQuestlineNode_Quest* Quest)
				{
					return Quest->QuestGuid == Receiver->QuestGuid;
				});
				auto* ImportedEntry = ImportedReceiver ? EntryOf((*ImportedReceiver)->GetInnerGraph()) : nullptr;
				if (!Verify.TestTrue(TEXT("Run Import Outcome Pins after opening the saved graph"),
					ImportedEntry && ExecuteEntryMenu(*ImportedEntry, TEXT("ImportOutcomePins")))) return false;
				// The independent disk copy runs beside the original registered asset.
				Reopened->SetQuestlineID(UniqueID + TEXT("_Readback"));
				FQuestlineGraphCompiler Compiler;
				if (!Verify.TestTrue(TEXT("The reopened graph still compiles after refreshing Entry pins"), Compiler.Compile(Reopened))) return false;
			}

			const bool bFirst = PlaysEntryRoute(Verify, *Reopened, Solved, true, bFirstCanReachTarget);
			const bool bSecond = PlaysEntryRoute(Verify, *Reopened, Solved, false, false);
			return bFirst && bSecond;
		};

		if (Mode == ECase::LinkedPlacements || bThroughForward)
		{
			FCompileFixture Parent(*(PackageName + TEXT("_Parent")));
			Parent.Graph->SetQuestlineID(UniqueID + TEXT("_Parent"));
			auto* Outer = Parent.Graph->QuestlineEdGraph.Get();
			for (const TCHAR* Label : {TEXT("Left"), TEXT("Right")})
			{
				auto* Linked = AddNode<UQuestlineNode_LinkedQuestline>(*Outer);
				Linked->NodeLabel = FText::FromString(Label);
				Linked->LinkedGraph = Fixture.Graph;
				Linked->RebuildOutcomePinsFromLinkedGraph();
				if (!Wire(EntryOf(Outer), TEXT("Entered"), Linked)) return false;
			}
			FQuestlineGraphCompiler Compiler;
			if (!Verify.TestTrue(TEXT("Compile the two placements and standalone asset"),
				Compiler.Compile(Parent.Graph) && Compiler.Compile(Fixture.Graph))) return false;
			const bool bLeft = PlaysEntryRoute(Verify, *Parent.Graph, Solved, true, true, TEXT("Left."), TEXT("Right"));
			const bool bRight = PlaysEntryRoute(Verify, *Parent.Graph, Solved, true, true, TEXT("Right."), TEXT("Left"));
			return SaveAndPlay(true) && bLeft && bRight;
		}

		UQuestlineNode_Step* ActivateOnDeactivation = nullptr;
		if (bDeactivated)
		{
			auto* Property = FindFProperty<FBoolProperty>(UQuestlineNode_Entry::StaticClass(), TEXT("bShowDeactivationPins"));
			if (!Property) return false;
			for (bool bShow : {true, false, true})
			{
				Entry->PreEditChange(Property);
				Property->SetPropertyValue_InContainer(Entry, bShow);
				FPropertyChangedEvent Changed(Property);
				Entry->PostEditChangeProperty(Changed);
				CheckWire(true);
				Verify.TestEqual(TEXT("Only the deactivation exit follows its toggle"), Entry->Pins.ContainsByPredicate([](const UEdGraphPin* Pin)
				{
					return Pin && Pin->PinType.PinCategory == TEXT("QuestDeactivated") && !Pin->bOrphanedPin;
				}), bShow);
			}
			auto** Output = Entry->Pins.FindByPredicate([](const UEdGraphPin* Pin)
			{
				return Pin && Pin->Direction == EGPD_Output && Pin->PinType.PinCategory == TEXT("QuestDeactivated");
			});
			auto* Start = AddNode<UQuestlineNode_Step>(*Inner);
			ActivateOnDeactivation = Start;
			auto* Stop = AddNode<UQuestlineNode_Step>(*Inner);
			Start->NodeLabel = FText::FromString(TEXT("StartOnDeactivation"));
			Stop->NodeLabel = FText::FromString(TEXT("StopOnDeactivation"));
			for (auto* Step : { Start, Stop })
			{
				Step->ObjectiveClass = UCountingQuestObjective::StaticClass();
				if (Step != Start || !bUnavailableDestination) Step->EnsureDeactivationPinsForAutowire();
			}
			if (!Verify.TestTrue(TEXT("Author both destinations of the deactivation output"),
				Output && Inner->GetSchema()->TryCreateConnection(*Output, Start->FindPinChecked(TEXT("Activate")))
				&& Inner->GetSchema()->TryCreateConnection(*Output, Stop->FindPinChecked(TEXT("Deactivate"))))) return false;
		}

		if (bOutcomeToDeactivate)
		{
			QuestCompilePublicationTests::SetReplay(*Fixture.Graph, true);
			auto* Tail = AddNode<UQuestlineNode_Step>(*Root);
			Tail->ObjectiveClass = UCountingQuestObjective::StaticClass();
			Tail->NodeLabel = FText::FromString(TEXT("Tail"));
			if (!Verify.TestTrue(TEXT("The same source has a later Any Outcome branch"),
				Wire(First, TEXT("Any Outcome"), Tail))) return false;
			auto* Stop = AddNode<UQuestlineNode_Step>(*Inner);
			Stop->ObjectiveClass = UCountingQuestObjective::StaticClass();
			Stop->NodeLabel = FText::FromString(TEXT("StopOnOutcome"));
			Stop->EnsureDeactivationPinsForAutowire();
			if (!Verify.TestTrue(TEXT("B starts the step that A's qualified outcome will stop"),
				PinFor(*Second) && Inner->GetSchema()->TryCreateConnection(PinFor(*Second), Stop->FindPinChecked(TEXT("Activate")))
				&& Inner->GetSchema()->TryCreateConnection(OriginalPin, Stop->FindPinChecked(TEXT("Deactivate"))))) return false;
		}

		if (bApply || bEntered || bDeactivated || bOutcomeToDeactivate)
		{
			PrepareEntryExport(*Root);
			if (bAmbiguousCreate && !Verify.TestTrue(TEXT("Expose both owners before export"),
				SetEntryExposure(*Entry, Second->QuestGuid, true))) return false;

			auto& Module = ISimpleQuestEditorModule::Get();
			TMap<FString, FString> Files;
			TArray<FString> Warnings;
			FString Error;
			if (!Verify.TestTrue(TEXT("Export the authored graph"), Module.ExportQuestline(Fixture.Graph, Format, nullptr, Files, Warnings, Error)))
			{
				Verify.AddError(Error);
				return false;
			}
			if (bAmbiguousCreate)
			{
				const FString PreviousKey = Entry->QuestGuid.ToString(EGuidFormats::Digits);
				const FString NewKey = FGuid::NewGuid().ToString(EGuidFormats::Digits);
				const FString QualifiedEdge = FString::Printf(TEXT("outcome(%s)"), *PinFor(*First)->PinName.ToString());
				int32 ChangedKeys = 0;
				int32 ChangedWires = 0;
				for (auto& [Name, Text] : Files)
				{
					ChangedKeys += Text.ReplaceInline(*PreviousKey, *NewKey, ESearchCase::IgnoreCase);
					ChangedWires += Text.ReplaceInline(*QualifiedEdge, TEXT("outcome(Solved)"), ESearchCase::CaseSensitive);
				}
				if (!Verify.TestTrue(TEXT("Export requests a new Entry with an ambiguous outcome"), ChangedKeys >= 2 && ChangedWires == 1))
					return false;

				FQuestInPlacePlan Plan, Applied;
				if (!Verify.TestTrue(TEXT("Read the replacement from the exported data"),
					Module.PlanInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, Plan, Error))) return false;
				Verify.TestTrue(TEXT("Refuse an ambiguous pin before the replacement is applied"), !Plan.Refusals.IsEmpty());
				Verify.TestTrue(TEXT("Apply reports the refusal even with orphan deletion enabled"),
					Module.ApplyInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, true, Plan, Applied, Error)
					&& !Applied.Refusals.IsEmpty());
				Verify.TestTrue(TEXT("The original Entry stays in the graph"), Inner->Nodes.Contains(Entry));
				return CheckWire(true);
			}

			if (bLegacyDeactivation || bUnavailableDestination)
			{
				int32 ChangedActivationCount = 0;
				for (auto& [Name, Text] : Files)
				{
					// v0.9.2 only exported the output category. The explicit alternative requests a missing input.
					ChangedActivationCount += Text.ReplaceInline(TEXT("on-deactivated-activate(Deactivated)"),
						bLegacyDeactivation ? TEXT("deactivates(Deactivated)") : TEXT("on-deactivated-deactivate(Deactivated)"));
					if (bLegacyDeactivation)
						Text.ReplaceInline(TEXT("on-deactivated-deactivate(Deactivated)"), TEXT("deactivates(Deactivated)"));
				}
				if (!Verify.TestEqual(TEXT("The source changes only the intended activation wire"), ChangedActivationCount, 1)) return false;
				auto* ActivateInput = ActivateOnDeactivation->FindPinChecked(TEXT("Activate"), EGPD_Input);
				if (!Verify.TestEqual(TEXT("One live deactivation output is connected to Activate"), ActivateInput->LinkedTo.Num(), 1)) return false;
				const auto* OriginalOutput = ActivateInput->LinkedTo[0];
				FQuestInPlacePlan Plan, Applied;
				if (!Verify.TestTrue(TEXT("Read the source data before editing"),
					Module.PlanInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, Plan, Error))) return false;
				Verify.TestTrue(TEXT("Apply detects the ambiguous or unavailable destination before editing"), !Plan.Refusals.IsEmpty());
				Verify.TestTrue(TEXT("Apply reports why the requested wire cannot replace the live route"),
					Module.ApplyInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, true, Plan, Applied, Error)
					&& !Applied.Refusals.IsEmpty());
				return Verify.TestTrue(TEXT("The refused file leaves the live Activate wire in place"),
					ActivateInput->LinkedTo.Num() == 1 && ActivateInput->LinkedTo[0] == OriginalOutput);
			}

			if (bEntered || bDeactivated || bOutcomeToDeactivate)
			{
				if (bDeactivated || bOutcomeToDeactivate)
				{
					FQuestInPlacePlan Unchanged;
					Verify.TestTrue(TEXT("Both explicit destinations compare unchanged against the live graph"),
						Module.PlanInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, Unchanged, Error)
						&& Unchanged.Refusals.IsEmpty() && Unchanged.AddedEdges.IsEmpty() && Unchanged.RemovedEdges.IsEmpty());
				}
				Fixture.Graph->SetQuestlineID(UniqueID + TEXT("_Source"));
				FString ImportedPath;
				if (!Verify.TestTrue(TEXT("Import a separate new asset"), Module.ImportQuestline(Files, Format,
					TEXT("/Game/SimpleQuestAutomation/") + UniqueID + TEXT("_Imported"), nullptr, ImportedPath, Warnings, Error)))
				{
					Verify.AddError(Error);
					return false;
				}
				TStrongObjectPtr<UQuestlineGraph> Imported(LoadObject<UQuestlineGraph>(nullptr, *ImportedPath));
				if (!Verify.TestNotNull(TEXT("Open the imported asset"), Imported.Get())) return false;
				ON_SCOPE_EXIT
				{
					auto* Package = Imported->GetPackage();
					const FString File = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
					ResetLoaders(Package);
					FAssetRegistryModule::PackageDeleted(Package);
					IFileManager::Get().Delete(*File);
					IFileManager::Get().DeleteDirectory(*FPaths::GetPath(File));
					Imported->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_DoNotDirty | REN_NonTransactional);
				};
				if (bDeactivated || bOutcomeToDeactivate)
				{
					TArray<UQuestlineNode_Quest*> Containers;
					Imported->QuestlineEdGraph->GetNodesOfClass(Containers);
					auto** FoundReceiver = Containers.FindByPredicate([](const UQuestlineNode_Quest* Quest)
					{
						return Quest->NodeLabel.ToString() == TEXT("Receiver");
					});
					if (!Verify.TestTrue(TEXT("Find the imported receiver"), FoundReceiver && (*FoundReceiver)->GetInnerGraph())) return false;
					TArray<UQuestlineNode_Step*> Steps;
					(*FoundReceiver)->GetInnerGraph()->GetNodesOfClass(Steps);
					const TArray<TPair<FString, FName>> ExpectedRoutes = bOutcomeToDeactivate
						? TArray<TPair<FString, FName>>{{TEXT("Target"), TEXT("Activate")}, {TEXT("StopOnOutcome"), TEXT("Deactivate")}}
						: TArray<TPair<FString, FName>>{{TEXT("StartOnDeactivation"), TEXT("Activate")}, {TEXT("StopOnDeactivation"), TEXT("Deactivate")}};
					const FName OutputCategory = bOutcomeToDeactivate ? TEXT("QuestOutcome") : TEXT("QuestDeactivated");
					for (const auto& [Label, Input] : ExpectedRoutes)
					{
						auto** Step = Steps.FindByPredicate([&Label](const UQuestlineNode_Step* Candidate)
						{
							return Candidate->NodeLabel.ToString() == Label;
						});
						const auto* Pin = Step ? (*Step)->FindPin(Input, EGPD_Input) : nullptr;
						Verify.TestTrue(*FString::Printf(TEXT("%s keeps input %s"), *Label, *Input.ToString()),
							Pin && Pin->LinkedTo.Num() == 1 && Pin->LinkedTo[0]->PinType.PinCategory == OutputCategory);
					}
					if (!bOutcomeToDeactivate) return true;

					const auto Play = [&](bool bCancel)
					{
						return WithEntryTestWorld(Verify, [&](UGameInstance& Game, UWorld& World)
						{
							using API = USimpleQuestBlueprintLibrary;
							const auto Tag = [&](const TCHAR* Path)
							{
								return FGameplayTag::RequestGameplayTag(
									FName(Imported->GetCompiledIdentityTag().ToString() + TEXT(".") + Path), false);
							};
							const auto Active = [&](const TCHAR* Path) { return API::GetActiveObjectiveForTag(&World, Tag(Path)); };
							const auto HasSolvedFact = [&](const TCHAR* Path)
							{
								const auto Fact = FQuestTagComposer::ResolvePathFactTag(Tag(Path), Solved.GetTagName());
								const auto* State = Game.GetSubsystem<UWorldStateSubsystem>();
								return Verify.TestTrue(*FString::Printf(TEXT("Recorded Solved for %s"), Path),
									Fact.IsValid() && State && State->HasFact(Fact));
							};
							API::StartQuestline(&World, Imported.Get());
							if (!Verify.TestTrue(TEXT("B starts the imported objective"), CompleteInstance(Active(TEXT("SecondSource.Work")), Solved)
								&& Active(TEXT("Receiver.StopOnOutcome")))) return false;
							if (!bCancel)
								return Verify.TestTrue(TEXT("A stops the objective and still starts its ordinary target"),
									CompleteInstance(Active(TEXT("FirstSource.Work")), Solved) && !Active(TEXT("Receiver.StopOnOutcome"))
									&& Active(TEXT("Receiver.Target")) && Active(TEXT("Tail"))
									&& HasSolvedFact(TEXT("SecondSource.Work")) && HasSolvedFact(TEXT("FirstSource.Work")));

							auto* Bus = Game.GetSubsystem<USignalSubsystem>();
							TStrongObjectPtr<UQuestEditingStartObserver> Stop(NewObject<UQuestEditingStartObserver>());
							TStrongObjectPtr<UQuestEditingStartObserver> Next(NewObject<UQuestEditingStartObserver>());
							TStrongObjectPtr<UQuestEditingStartObserver> Later(NewObject<UQuestEditingStartObserver>());
							Bus->SubscribeMessage(Tag(TEXT("Tail")), Later.Get(), &UQuestEditingStartObserver::Observe);
							bool bStopped = false;
							Stop->FirstStart = [&] { bStopped = true; API::EndQuestlineRun(&World, Imported.Get()); };
							Bus->SubscribeMessage(Tag(TEXT("Receiver.StopOnOutcome")), Stop.Get(), &UQuestEditingStartObserver::CancelAtDeactivation);
							Bus->SubscribeMessage(Tag(TEXT("Receiver.Target")), Next.Get(), &UQuestEditingStartObserver::Observe);
							CompleteInstance(Active(TEXT("FirstSource.Work")), Solved);
							Verify.TestTrue(TEXT("Stopping a nested Entry also stops the outer Any Outcome branch"),
								!Active(TEXT("Tail")) && Later->Starts == 0);
							Verify.TestTrue(TEXT("Stopping the named route suppresses its next target and Started"),
								bStopped && !Active(TEXT("Receiver.Target")) && Next->Starts == 0);

							API::StartQuestline(&World, Imported.Get());
							return Verify.TestTrue(TEXT("A fresh run in the same world resumes both routes once"),
								CompleteInstance(Active(TEXT("SecondSource.Work")), Solved)
								&& Active(TEXT("Receiver.StopOnOutcome"))
								&& CompleteInstance(Active(TEXT("FirstSource.Work")), Solved)
								&& !Active(TEXT("Receiver.StopOnOutcome")) && Active(TEXT("Receiver.Target"))
								&& Active(TEXT("Tail")) && Next->Starts == 1 && Later->Starts == 1
								&& HasSolvedFact(TEXT("SecondSource.Work")) && HasSolvedFact(TEXT("FirstSource.Work")));
						});
					};
					const bool bOrdinary = Play(false);
					const bool bCancelled = Play(true);
					return bOrdinary && bCancelled;
				}

				const bool bA = PlaysEntryRoute(Verify, *Imported, Solved, true, true, FString(), nullptr, true);
				const bool bB = PlaysEntryRoute(Verify, *Imported, Solved, false, false, FString(), nullptr, true);
				return bA && bB;
			}

			Inner->GetSchema()->BreakSinglePinLink(OriginalPin, TargetInput);
			if (!Verify.TestTrue(TEXT("Swap which owner is represented by the only visible pin"),
				SetEntryExposure(*Entry, First->QuestGuid, false) && SetEntryExposure(*Entry, Second->QuestGuid, true))) return false;
			const bool bWired = (Mode == ECase::ApplyWired);
			if (bWired && !Verify.TestTrue(TEXT("Second source already wired to the same target"),
				Inner->GetSchema()->TryCreateConnection(PinFor(*Second), TargetInput))) return false;

			FQuestInPlacePlan Plan, Applied;
			{
				const FScopedTransaction Transaction(FText::FromString(TEXT("Apply exported Entry signals")));
				if (!Verify.TestTrue(TEXT("Apply the original export through the Source Data pipeline"),
					Module.PlanInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, Plan, Error)
					&& Module.ApplyInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, false, Plan, Applied, Error)))
				{
					Verify.AddError(Error);
					return false;
				}
			}
			auto CheckOwner = [&](const UEdGraphPin* Expected)
			{
				const auto& Connections = Target->FindPinChecked(TEXT("Activate"))->LinkedTo;
				return Expected ? Connections.Num() == 1 && Connections[0] == Expected : Connections.IsEmpty();
			};
			Verify.TestTrue(TEXT("Apply replaces the same label with the right owner"), PinFor(*First) && CheckOwner(PinFor(*First)));
			Verify.TestTrue(TEXT("Undo Apply restores the original edit"), GEditor->UndoTransaction() && CheckOwner(bWired ? PinFor(*Second) : nullptr));
			Verify.TestTrue(TEXT("Redo Apply restores the exported signal and connection"), GEditor->RedoTransaction() && PinFor(*First) && CheckOwner(PinFor(*First)));
			Verify.TestTrue(TEXT("Import Outcome Pins can run again without reassigning the wire"), Import());
			const auto* Current = PinFor(*First);
			Verify.TestTrue(TEXT("The imported route remains on the first source when both are visible"), Current && CheckOwner(Current));
			return SaveAndPlay(true);
		}

		if (bDetails)
		{
			if (!Verify.TestTrue(TEXT("Hide the first source, then expose the second in Details"),
				SetEntryExposure(*Entry, First->QuestGuid, false) && SetEntryExposure(*Entry, Second->QuestGuid, true))) return false;
			CheckWire(false);
			Verify.TestTrue(TEXT("Undo both property edits"), GEditor->UndoTransaction() && GEditor->UndoTransaction());
			CheckWire(true);
			Verify.TestTrue(TEXT("Redo both property edits"), GEditor->RedoTransaction() && GEditor->RedoTransaction());
			CheckWire(false);
			SaveAndPlay(false);
			if (!Verify.TestTrue(TEXT("Show the original source again"), SetEntryExposure(*Entry, First->QuestGuid, true))) return false;
		}
		else if (Mode == ECase::ClearUnused)
		{
			if (!Verify.TestTrue(TEXT("Clear unused pins through the Entry menu"), ExecuteEntryMenu(*Entry, TEXT("ClearUnusedIncomingPins")))) return false;
			CheckWire(true);
			Verify.TestTrue(TEXT("Undo Clear Unused"), GEditor->UndoTransaction());
			CheckWire(true);
			Verify.TestTrue(TEXT("Redo Clear Unused"), GEditor->RedoTransaction());
		}
		else
		{
			for (auto* Source : { First, Second })
			{
				Root->GetSchema()->BreakSinglePinLink(Source->FindPinChecked(Solved.GetTagName()), Receiver->FindPinChecked(TEXT("Activate")));
			}
			if (!Verify.TestTrue(TEXT("Import after unplugging both sources"), Import())) return false;
			CheckWire(false);
			Verify.TestTrue(TEXT("Undo Import while the sources are disconnected"), GEditor->UndoTransaction());
			CheckWire(true);
			Verify.TestTrue(TEXT("Redo Import while the sources are disconnected"), GEditor->RedoTransaction());
			CheckWire(false);
			if (!Verify.TestTrue(TEXT("Restore both sources and import them"),
				Wire(First, Solved.GetTagName(), Receiver) && Wire(Second, Solved.GetTagName(), Receiver) && Import())) return false;
			CheckWire(true);
			Verify.TestTrue(TEXT("Undo the second Import"), GEditor->UndoTransaction());
			CheckWire(false);
			Verify.TestTrue(TEXT("Redo the second Import"), GEditor->RedoTransaction());
		}
		CheckWire(true);
		return SaveAndPlay(true);
	}
};

}

class FQuestEntryEditorContract : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Label);
};

bool FQuestEntryEditorContract::RunVariant(const FString& Label)
{
	return QuestEntryTests::Run<QuestEntryTests::FEditorScenario>(*this, QuestEntryTests::EditorCases, Label);
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_ApplyJsonAmbiguousCreate, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.ApplyJsonAmbiguousCreate", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_ApplyJsonAmbiguousCreate::RunTest(const FString&)
{
	return RunVariant(TEXT("ApplyJsonAmbiguousCreate"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_ApplyJsonFree, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.ApplyJsonFree", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_ApplyJsonFree::RunTest(const FString&)
{
	return RunVariant(TEXT("ApplyJsonFree"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_ApplyJsonWired, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.ApplyJsonWired", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_ApplyJsonWired::RunTest(const FString&)
{
	return RunVariant(TEXT("ApplyJsonWired"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_ApplyTsvAmbiguousCreate, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.ApplyTsvAmbiguousCreate", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_ApplyTsvAmbiguousCreate::RunTest(const FString&)
{
	return RunVariant(TEXT("ApplyTsvAmbiguousCreate"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_ApplyTsvFree, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.ApplyTsvFree", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_ApplyTsvFree::RunTest(const FString&)
{
	return RunVariant(TEXT("ApplyTsvFree"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_ApplyTsvWired, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.ApplyTsvWired", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_ApplyTsvWired::RunTest(const FString&)
{
	return RunVariant(TEXT("ApplyTsvWired"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_ClearUnused, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.ClearUnused", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_ClearUnused::RunTest(const FString&)
{
	return RunVariant(TEXT("ClearUnused"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_DeactivatedLegacyJson, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.DeactivatedLegacyJson", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_DeactivatedLegacyJson::RunTest(const FString&)
{
	return RunVariant(TEXT("DeactivatedLegacyJson"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_DeactivatedLegacyTsv, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.DeactivatedLegacyTsv", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_DeactivatedLegacyTsv::RunTest(const FString&)
{
	return RunVariant(TEXT("DeactivatedLegacyTsv"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_DeactivatedOutput, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.DeactivatedOutput", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_DeactivatedOutput::RunTest(const FString&)
{
	return RunVariant(TEXT("DeactivatedOutput"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_DetailsExposure, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.DetailsExposure", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_DetailsExposure::RunTest(const FString&)
{
	return RunVariant(TEXT("DetailsExposure"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_EnteredRoundTrip, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.EnteredRoundTrip", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_EnteredRoundTrip::RunTest(const FString&)
{
	return RunVariant(TEXT("EnteredRoundTrip"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_ExternalSourceMoved, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.ExternalSourceMoved", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_ExternalSourceMoved::RunTest(const FString&)
{
	return RunVariant(TEXT("ExternalSourceMoved"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_ImportReturnedSources, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.ImportReturnedSources", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_ImportReturnedSources::RunTest(const FString&)
{
	return RunVariant(TEXT("ImportReturnedSources"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_LinkedPlacements, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.LinkedPlacements", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_LinkedPlacements::RunTest(const FString&)
{
	return RunVariant(TEXT("LinkedPlacements"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_LinkedPlacementsThroughForward, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.LinkedPlacementsThroughForward", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_LinkedPlacementsThroughForward::RunTest(const FString&)
{
	return RunVariant(TEXT("LinkedPlacementsThroughForward"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_OutcomeToDeactivateJson, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.OutcomeToDeactivateJson", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_OutcomeToDeactivateJson::RunTest(const FString&)
{
	return RunVariant(TEXT("OutcomeToDeactivateJson"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_OutcomeToDeactivateTsv, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.OutcomeToDeactivateTsv", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_OutcomeToDeactivateTsv::RunTest(const FString&)
{
	return RunVariant(TEXT("OutcomeToDeactivateTsv"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_UnavailableWireDestination, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.UnavailableWireDestination", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_UnavailableWireDestination::RunTest(const FString&)
{
	return RunVariant(TEXT("UnavailableWireDestination"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestExternalEntryPlacements, "SimpleQuest.GraphEditor.ExternalEntryPlacements",
	QuestGraphEditingTests::Flags)
bool FQuestExternalEntryPlacements::RunTest(const FString&)
{
	using namespace QuestGraphEditingTests;
	FCompileFixture Parent(*NewPackageName()), Child(*NewPackageName());
	Parent.Graph->SetQuestlineID(TEXT("Parent_") + FGuid::NewGuid().ToString(EGuidFormats::Digits));
	Child.Graph->SetQuestlineID(TEXT("Child_") + FGuid::NewGuid().ToString(EGuidFormats::Digits));
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Root = Parent.Graph->QuestlineEdGraph.Get();
	auto* Inner = Child.Graph->QuestlineEdGraph.Get();
	auto FindEntry = [](UEdGraph& Canvas)
	{
		TArray<UQuestlineNode_Entry*> Entries;
		Canvas.GetNodesOfClass(Entries);
		return Entries.Num() == 1 ? Entries[0] : nullptr;
	};
	auto Wire = [](UEdGraphNode& From, FName Output, UEdGraphNode& To, FName Input = TEXT("Activate"))
	{
		return From.GetSchema()->TryCreateConnection(From.FindPinChecked(Output, EGPD_Output), To.FindPinChecked(Input, EGPD_Input));
	};
	auto AddSource = [&](const TCHAR* Label)
	{
		auto* Source = AddNode<UQuestlineNode_Quest>(*Root);
		Source->NodeLabel = FText::FromString(Label);
		auto* SourceCanvas = Source->GetInnerGraph();
		auto* Work = AddNode<UQuestlineNode_Step>(*SourceCanvas);
		Work->NodeLabel = FText::FromString(TEXT("Work"));
		Work->ObjectiveClass = UCountingQuestObjective::StaticClass();
		auto* Exit = AddNode<UQuestlineNode_Exit>(*SourceCanvas);
		Exit->OutcomeTag = Solved;
		Source->RebuildOutcomePinsFromInnerGraph();
		return Wire(*FindEntry(*Root), TEXT("Entered"), *Source) && Wire(*FindEntry(*SourceCanvas), TEXT("Entered"), *Work)
			&& Wire(*Work, TEXT("Any Outcome"), *Exit, TEXT("Outcome")) ? Source : nullptr;
	};
	auto* First = AddSource(TEXT("FirstSource"));
	auto* Second = AddSource(TEXT("SecondSource"));
	if (!TestTrue(TEXT("Independent external sources expose the same named outcome"), First && Second)) return false;
	for (const TCHAR* Label : {TEXT("Left"), TEXT("Right")})
	{
		auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(*Root);
		Placement->NodeLabel = FText::FromString(Label);
		Placement->LinkedGraph = Child.Graph;
		Placement->RebuildOutcomePinsFromLinkedGraph();
		if (!TestTrue(TEXT("Both sources can enter either placement"),
			Wire(*First, Solved.GetTagName(), *Placement) && Wire(*Second, Solved.GetTagName(), *Placement))) return false;
	}

	FAssetRegistryModule::AssetCreated(Parent.Graph);
	ON_SCOPE_EXIT { FAssetRegistryModule::AssetDeleted(Parent.Graph); };
	auto* Entry = FindEntry(*Inner);
	if (!TestTrue(TEXT("Import the actual external connections"), Entry && ExecuteEntryMenu(*Entry, TEXT("ImportOutcomePins"))))
		return false;
	const FSoftObjectPath ParentPath(Parent.Graph);
	const auto* Signal = Entry->IncomingSignals.FindByPredicate([First, &ParentPath, Solved](const FIncomingSignalPinSpec& Candidate)
	{
		return Candidate.IsSource(ParentPath, First->QuestGuid, Solved);
	});
	if (!TestNotNull(TEXT("The imported signal belongs to the specified external asset and source"), Signal)) return false;
	auto* Target = AddNode<UQuestlineNode_Step>(*Inner);
	Target->NodeLabel = FText::FromString(TEXT("Target"));
	Target->ObjectiveClass = UCountingQuestObjective::StaticClass();
	auto* Outcome = Entry->FindActiveOutcomePin(*Signal);
	if (!TestTrue(TEXT("Target listens only for the qualified signal"),
		Outcome && Inner->GetSchema()->TryCreateConnection(Outcome, Target->FindPinChecked(TEXT("Activate"))))) return false;

	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Compile the parent with both external Entry placements"), Compiler.Compile(Parent.Graph))) return false;
	for (const TCHAR* TargetPath : {TEXT("Left.Target"), TEXT("Right.Target")})
	{
		PlaysEntryRoute(*this, *Parent.Graph, Solved, true, true, FString(), nullptr, false, TargetPath);
		PlaysEntryRoute(*this, *Parent.Graph, Solved, false, false, FString(), nullptr, false, TargetPath);
	}
	return true;
}

#endif

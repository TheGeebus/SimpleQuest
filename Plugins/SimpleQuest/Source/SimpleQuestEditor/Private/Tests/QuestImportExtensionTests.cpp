// SPDX-License-Identifier: MIT
#include "Tests/QuestImportExtensionFixture.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Tests/QuestGraphFixture.h"
#include "Engine/Blueprint.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Resolver/QuestGraphStaging.h"
#include "Tests/QuestRuntimeFixture.h"
#include "Utilities/QuestlineGraphCompiler.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "Resolver/QuestPlanReport.h"
#include "Resolver/QuestInPlacePlan.h"
#include "Editor/TransBuffer.h"
#include "Editor.h"
#include "ScopedTransaction.h"
#include "Misc/ScopeExit.h"
#include "Quests/QuestNodeBase.h"
#include "Nodes/QuestlineNode_Entry.h"

namespace QuestImportExtension
{
	struct FSource : QuestTestFixtures::FCompileFixture
	{
		TArray<UQuestImportExtensionStep*> Nodes;
		ISimpleQuestEditorModule& Module = ISimpleQuestEditorModule::Get();
		TMap<FString,FString> Files;
		FString Error;

		explicit FSource(UClass* Receiver = nullptr) : FCompileFixture(*(TEXT("/Temp/Import_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)))
		{
			auto& Level = *Graph->QuestlineEdGraph;
			Level.Schema = UQuestImportExtensionSchema::StaticClass();
			Graph->SetQuestlineID(Package->GetName().RightChop(6));
			for (int32 I = 0; I < 3; ++I)
			{
				auto* Node = NewObject<UQuestImportExtensionStep>(&Level,
					I == 1 && Receiver ? Receiver : UQuestImportExtensionStep::StaticClass(), NAME_None, RF_Transactional);
				Node->CreateNewGuid();
				Node->NodeLabel = FText::FromString(FString::Printf(TEXT("Probe%d"),I));
				Node->ObjectiveClass = UCountingQuestObjective::StaticClass();
				Node->NumberOfElements = 1;
				Node->AllocateDefaultPins();
				Level.AddNode(Node,false,false);
				Nodes.Add(Node);
			}
			for (UEdGraphNode* Node : Level.Nodes)
			{
				auto* Base = Cast<UQuestlineNodeBase>(Node);
				if (Base && !Base->QuestGuid.IsValid()) Base->QuestGuid = FGuid::NewGuid();
				if (auto* Step = Cast<UQuestlineNode_Step>(Node))
				{
					Step->DisplayData = nullptr;
					Step->NodeLabel = FText::ChangeKey(TEXT("SimpleQuestTests"), Step->QuestGuid.ToString(), Step->NodeLabel);
				}
			}
		}
		bool Export()
		{
			TArray<FString> Warnings;
			return Module.ExportQuestline(Graph, TEXT("JSON"), nullptr, Files, Warnings, Error);
		}
		bool Plan(FQuestInPlacePlan& Out) { return Module.PlanInPlaceImport(Files, TEXT("JSON"), Graph, nullptr, false, Out, Error); }
		bool Apply(const FQuestInPlacePlan& Reviewed, FQuestInPlacePlan& Out)
		{
			return Module.ApplyInPlaceImport(Files, TEXT("JSON"), Graph, nullptr, false, false, Reviewed, Out, Error);
		}
	};

	struct FCompiler : FQuestlineGraphCompiler
	{
		bool All = false;
		int32 Calls = 0;
		FGameplayTag Facts[2] = { FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved")),
			FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.AnyOutcome")) };
		virtual FPrerequisiteExpression CompilePrerequisiteExpression(UEdGraphPin* Input, const FString& Prefix, TArray<FString>& Visited) override
		{
			if (Input->LinkedTo.Num() != 2) return FQuestlineGraphCompiler::CompilePrerequisiteExpression(Input, Prefix, Visited);
			++Calls;
			FPrerequisiteExpression Result;
			Result.RootIndex = Result.AddCombinator(All ? EPrerequisiteExpressionType::And : EPrerequisiteExpressionType::Or);
			for (auto Fact : Facts) Result.AddCombinatorChild(Result.RootIndex, Result.AddFactLeaf(Fact));
			return Result;
		}
	};
}

class FQuestImportExtensions : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Case);
};

bool FQuestImportExtensions::RunVariant(const FString& Case)
{
	using namespace QuestImportExtension;
	FSource F;
	auto* A = F.Nodes[0];
	auto* B = F.Nodes[1];
	auto* C = F.Nodes[2];
	auto* Schema = A->GetSchema();
	FQuestInPlacePlan Reviewed, Applied;
	if (Case == TEXT("Undo"))
	{
		A->NumberOfElements = 3;
		if (!F.Export()) return false;
		A->NumberOfElements = 1;
		auto* Undo = NewObject<UTransBuffer>();
		Undo->Initialize(8 * 1024 * 1024);
		TGuardValue<TObjectPtr<UTransactor>> ScopedUndo(GEditor->Trans, Undo);
		auto* External = NewObject<UQuestlineNode_Step>(GetTransientPackage(),NAME_None,RF_Transactional);
		External->NodePosX = External->NodePosY = 0;
		UQuestImportExtensionStep::OnWrite = [External] { External->Modify(); ++External->NodePosX; };
		auto Hook = FCoreUObjectDelegates::OnObjectPropertyChanged.AddLambda([External](UObject* Object, FPropertyChangedEvent& Event)
		{
			if (Event.GetPropertyName() != TEXT("NumberOfElements")) return;
			External->Modify();
			++External->NodePosY;
		});
		ON_SCOPE_EXIT
		{
			FCoreUObjectDelegates::OnObjectPropertyChanged.Remove(Hook);
			UQuestImportExtensionStep::OnWrite = nullptr;
		};
		auto Verify = [&](const TCHAR* Phase, int32 Count)
		{
			TestEqual(FString(Phase) + TEXT(" extension override"), External->NodePosX, Count);
			TestEqual(FString(Phase) + TEXT(" UE subscriber"), External->NodePosY, Count);
		};
		if (!F.Plan(Reviewed)) return false;
		Verify(TEXT("Plan"),0);
		{
			FScopedTransaction Edit(FText::FromString(TEXT("Import a counter")));
			if (!F.Apply(Reviewed,Applied)) return false;
		}
		TestEqual(TEXT("Author value changed"), A->NumberOfElements,3);
		Verify(TEXT("Apply"),1);
		TestTrue(TEXT("Undo"), Undo->Undo());
		Verify(TEXT("Undo"),0);
		TestTrue(TEXT("Redo"), Undo->Redo());
		Verify(TEXT("Redo"),1);
		FQuestInPlacePlan Again, Nothing;
		if (!F.Plan(Again) || !F.Apply(Again, Nothing)) return false;
		Verify(TEXT("Unchanged"),1);

		// A third-party hook can invalidate an edit only after it observes the real write.
		// This must not be reported as an untouched graph or a successful compile.
		A->NumberOfElements = 1;
		FQuestInPlacePlan Rejected, Fresh;
		if (!F.Plan(Fresh)) return false;
		int32 IrreversibleCalls = 0;
		UQuestImportExtensionStep::OnWrite = [External, A, &IrreversibleCalls]
		{
			++IrreversibleCalls;
			External->Modify();
			++External->NodePosX;
			A->NumberOfElements = 5;
		};
		{
			FScopedTransaction Edit(FText::FromString(TEXT("Rejected counter edit")));
			if (!F.Apply(Fresh, Rejected)) return false;
		}
		UQuestImportExtensionStep::OnWrite = nullptr;
		if (!TestTrue(TEXT("Refused after editing"), Rejected.Execution.IsSet() && Rejected.Execution->bRefused
			&& Rejected.Execution->ChangedAnything() && !Rejected.Refusals.IsEmpty())) return false;
		TestTrue(TEXT("Rejected edit was not compiled"), Rejected.Execution->GraphsCompiled == 0
			&& !Rejected.Execution->bCompileSucceeded);
		TestTrue(TEXT("Report distinguishes an edit needing Undo"),
			BuildQuestPlanSummary(Rejected, EQuestPlanSubject::Questline).Contains(TEXT("Undo")));
		TestEqual(TEXT("Hook changed the actual graph"), A->NumberOfElements, 5);
		Verify(TEXT("Rejected"),2);
		TestTrue(TEXT("Undo rejected edit"), Undo->Undo());
		TestEqual(TEXT("Undo restored graph"), A->NumberOfElements, 1);
		Verify(TEXT("Restored"),1);
		TestEqual(TEXT("The external call ran exactly once and cannot be undone"), IrreversibleCalls, 1);
	}
	else if (Case == TEXT("Wire"))
	{
		auto* Out = A->FindPinChecked(TEXT("Go"));
		auto* In = B->FindPinChecked(TEXT("Receive"));
		if (!Schema->TryCreateConnection(Out,In) || !F.Export()) return false;
		Out->BreakLinkTo(In);
		if (!F.Plan(Reviewed) || !F.Apply(Reviewed,Applied)) return false;
		TestTrue(TEXT("Exported custom wire round trips"), Out->LinkedTo.Contains(In));
		Out->BreakAllPinLinks();
		// A source selector and a destination category do not identify a second, distinct input.
		{
			TGuardValue<bool> ExtraInput(UQuestImportExtensionStep::bTwoInputs, true);
			auto* Other = B->CreatePin(EGPD_Input, TEXT("ProjectFlow"), TEXT("Other"));
			if (!Schema->TryCreateConnection(Out, Other) || !F.Export()) return false;
			Out->BreakLinkTo(Other);
			FQuestInPlacePlan UnknownInput;
			const bool bPlanned = F.Plan(UnknownInput);
			TestTrue(TEXT("An ambiguous destination is rejected before applying the import"),
				!bPlanned || !UnknownInput.Refusals.IsEmpty());
			TestTrue(TEXT("The diagnostic identifies the ambiguous destination role"),
				UnknownInput.Refusals.ContainsByPredicate([](const FString& Reason)
				{
					return Reason.Contains(TEXT("multiple inputs")) && Reason.Contains(TEXT("ProjectFlow"));
				}));
			TestTrue(TEXT("Planning leaves both candidate inputs untouched"),
				In->LinkedTo.IsEmpty() && Other->LinkedTo.IsEmpty());
			B->RemovePin(Other);
		}
		if (!Schema->TryCreateConnection(Out, In) || !F.Export()) return false;
		Out->BreakLinkTo(In);
		A->CreatePin(EGPD_Output,TEXT("ProjectFlow"),TEXT("Go"));
		FQuestInPlacePlan Ambiguous;
		TestTrue(TEXT("Ambiguous selector refused"), !F.Plan(Ambiguous) || !Ambiguous.Refusals.IsEmpty());
		// An external generated class does not opt into running its pin builder during preview.
		auto* Package = CreatePackage(*(TEXT("/Temp/ExternalPins_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
		UBlueprint* BP = FKismetEditorUtilities::CreateBlueprint(UQuestImportExtensionStep::StaticClass(), Package,
			TEXT("BP_ExternalStep"), BPTYPE_Normal);
		if (!BP || !BP->GeneratedClass || !TestFalse(TEXT("No external pin preview"),
			QuestGraphStaging::CanProjectPins(*BP->GeneratedClass.Get()))) return false;
		TGuardValue<bool> Two(UQuestImportExtensionStep::bTwoInputs, true);
		FSource OtherGraph(BP->GeneratedClass);
		auto* Destination = OtherGraph.Nodes[1];
		auto* Output = OtherGraph.Nodes[0]->FindPinChecked(TEXT("Go"));
		auto* Other = Destination->FindPinChecked(TEXT("Other"));
		Destination->NumberOfElements = 3;
		if (!OtherGraph.Export()) return false;
		Destination->NumberOfElements = 1;
		FQuestInPlacePlan PropertyOnly;
		if (!TestTrue(TEXT("An extension can still change a property with no new wire"),
			OtherGraph.Plan(PropertyOnly) && PropertyOnly.Refusals.IsEmpty())) return false;
		OtherGraph.Files.Reset();
		Destination->NumberOfElements = 3;
		if (!Output->GetOwningNode()->GetSchema()->TryCreateConnection(Output, Other) || !OtherGraph.Export()) return false;
		Output->BreakLinkTo(Other);
		Destination->NumberOfElements = 1;
		int32 Writes = 0;
		UQuestImportExtensionStep::OnWrite = [&] { ++Writes; };
		ON_SCOPE_EXIT { UQuestImportExtensionStep::OnWrite = nullptr; };
		FQuestInPlacePlan Pending, Result;
		const bool bPlanned = OtherGraph.Plan(Pending);
		const bool bAllowed = bPlanned && Pending.Refusals.IsEmpty();
		if (bAllowed) OtherGraph.Apply(Pending, Result);
		TestFalse(TEXT("Unknown future input layout stops before Apply"), bAllowed);
		TestTrue(TEXT("Refusal tells the extension author how to support projection"),
			Pending.Refusals.ContainsByPredicate([](const FString& Error) { return Error.Contains(TEXT("QuestPreviewPins")); }));
		TestEqual(TEXT("No property callback escaped"), Writes, 0);
		TestTrue(TEXT("The destination property is unchanged"), Destination->NumberOfElements == 1);
		TestTrue(TEXT("Both external inputs remain untouched"),
			Destination->FindPinChecked(TEXT("Receive"))->LinkedTo.IsEmpty() &&
			Destination->FindPinChecked(TEXT("Other"))->LinkedTo.IsEmpty());
	}
	else
	{
		auto* In = C->FindPinChecked(TEXT("Prerequisites"));
		auto* Left = A->FindPinChecked(TEXT("ConditionOut"));
		auto* Right = B->FindPinChecked(TEXT("ConditionOut"));
		if (!Schema->TryCreateConnection(Left,In) || !Schema->TryCreateConnection(Right,In)) return false;
		const auto VerifyPublished = [&](bool All, const FGameplayTag* Facts)
		{
			// Check what the game will evaluate, including the compiler's publication step.
			const UQuestNodeBase* Published = nullptr;
			for (const auto& Pair : F.Graph->GetCompiledNodes())
			{
				if (Pair.Value && Pair.Value->GetAuthoredNodeGuid() == C->QuestGuid) Published = Pair.Value.Get();
			}
			if (!TestNotNull(TEXT("Compiled node at the authored placement"), Published)) return false;
			for (int32 Mask = 0; Mask != 4; ++Mask)
			{
				QuestTestFixtures::FQuestWorld Game;
				auto* State = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
				for (int32 I = 0; I < 2; ++I) if ((1 << I) & Mask) State->AddFact(Facts[I]);
				const bool Actual = Published->GetPrerequisiteExpression().Evaluate(State, nullptr);
				TestEqual(FString::Printf(TEXT("Published %s, input %d"), All ? TEXT("AND") : TEXT("OR"), Mask),
					Actual, All ? Mask == 3 : Mask != 0);
			}
			return !HasAnyErrors();
		};
		for (const bool All : {false, true})
		{
			FCompiler Compiler;
			Compiler.All = All;
			if (!TestTrue(TEXT("Custom schema reaches the compiler"), Compiler.Compile(F.Graph))) return false;
			if (!TestEqual(TEXT("One expression"), Compiler.Calls, 1) || !VerifyPublished(All, Compiler.Facts)) return false;
		}
		if (!F.Export()) return false;
		F.Module.RegisterCompilerFactory(FQuestlineCompilerFactoryDelegate::CreateLambda([]() -> TUniquePtr<FQuestlineGraphCompiler>
		{
			return MakeUnique<FCompiler>();
		}));
		ON_SCOPE_EXIT { F.Module.UnregisterCompilerFactory(); };
		Right->BreakLinkTo(In);
		if (!F.Plan(Reviewed) || !F.Apply(Reviewed,Applied)) return false;
		TestTrue(TEXT("Import preserves custom input capacity"), In->LinkedTo.Num() == 2 && In->LinkedTo.Contains(Right));
		if (!VerifyPublished(false, FCompiler().Facts)) return false;
	}
	return !HasAnyErrors();
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestImportExtensions_Schema, FQuestImportExtensions, "SimpleQuest.Resolver.Extension.Schema", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FQuestImportExtensions_Schema::RunTest(const FString&)
{
	return RunVariant(TEXT("Schema"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestImportExtensions_Undo, FQuestImportExtensions, "SimpleQuest.Resolver.Extension.Undo", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FQuestImportExtensions_Undo::RunTest(const FString&)
{
	return RunVariant(TEXT("Undo"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestImportExtensions_Wire, FQuestImportExtensions, "SimpleQuest.Resolver.Extension.Wire", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FQuestImportExtensions_Wire::RunTest(const FString&)
{
	return RunVariant(TEXT("Wire"));
}
#endif

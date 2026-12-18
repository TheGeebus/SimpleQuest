// SPDX-License-Identifier: MIT
#pragma once

namespace QuestEntryTests
{
using namespace QuestGraphEditingTests;

enum class ECase : uint8
{
	ImportReturnedSources, ClearUnused, DetailsExposure,
	ApplyFree, ApplyWired, ApplyAmbiguousCreate,
	EnteredRoundTrip, LinkedPlacements, LinkedPlacementsThroughForward,
	DeactivatedOutput, DeactivatedLegacy, ExternalSourceMoved,
	OutcomeToDeactivate, UnavailableWireDestination, DeferredEntryRoundTrip,
	DeferredEntryLegacy, CancelledEntry, QualifiedPrerequisite,
	EnteredGatePrerequisite, HiddenDeactivationInput, HeldEntryOrder,
	HoldDeactivationHandoff, HoldDeactivationForwardBypass, HoldDeactivationForwardParked,
	DeactivationDoesNotQualifyAsOutcome, HoldDeactivationGroupBypass, HoldDeactivationGroupParked,
	ReentrantDeferredEntry, CaptureReplaysHeldEntryOnce, RefusedActivationKeepsProgressContext,
	GiveStartsWithFreshContext, DeferredOwnerRemovedDuringPublish, DeferredOwnerCancelledDuringPublish,
	StepCancelledInStarted, CaptureWhileStartedAddsHold, RefusalCallbackCanCancel,
	CaptureWaitsForRelease, CaptureWaitsForRestore, DeferredCompletionSave,
	DeferredCompletionAfterRename, DeferredCompletionAfterRenameInQuestlinePath, EndRunCancelsReplayBatch,
	EndRunCancelsRootEntry, EndRunCancelsContainerEntry, EndRunCancelsContainerEntryFromTarget,
	CaptureWaitsForBlockAndDeactivate, DeferredCompletionAfterFinalProgress, ImportedRootsOwnTheirSaveState,
	ImportedRootsLegacyForward, ImportedRootsLegacyReverse, ImportedRootsLegacyAutomatic, ImportedRootsLegacyMixed,
};

struct FExample
{
	const TCHAR* Label;
	ECase Mode;
	const TCHAR* Format = TEXT("JSON");
};

const FExample EditorCases[] =
{
	{TEXT("ImportReturnedSources"), ECase::ImportReturnedSources},
	{TEXT("ClearUnused"), ECase::ClearUnused},
	{TEXT("DetailsExposure"), ECase::DetailsExposure},
	{TEXT("ApplyJsonFree"), ECase::ApplyFree},
	{TEXT("ApplyJsonWired"), ECase::ApplyWired},
	{TEXT("ApplyTsvFree"), ECase::ApplyFree, TEXT("TSV")},
	{TEXT("ApplyTsvWired"), ECase::ApplyWired, TEXT("TSV")},
	{TEXT("ApplyJsonAmbiguousCreate"), ECase::ApplyAmbiguousCreate},
	{TEXT("ApplyTsvAmbiguousCreate"), ECase::ApplyAmbiguousCreate, TEXT("TSV")},
	{TEXT("EnteredRoundTrip"), ECase::EnteredRoundTrip},
	{TEXT("LinkedPlacements"), ECase::LinkedPlacements},
	{TEXT("LinkedPlacementsThroughForward"), ECase::LinkedPlacementsThroughForward},
	{TEXT("DeactivatedOutput"), ECase::DeactivatedOutput},
	{TEXT("DeactivatedLegacyJson"), ECase::DeactivatedLegacy},
	{TEXT("DeactivatedLegacyTsv"), ECase::DeactivatedLegacy, TEXT("TSV")},
	{TEXT("ExternalSourceMoved"), ECase::ExternalSourceMoved},
	{TEXT("OutcomeToDeactivateJson"), ECase::OutcomeToDeactivate},
	{TEXT("OutcomeToDeactivateTsv"), ECase::OutcomeToDeactivate, TEXT("TSV")},
	{TEXT("UnavailableWireDestination"), ECase::UnavailableWireDestination},
};

const FExample ActivationCases[] =
{
	{TEXT("QualifiedPrerequisite"), ECase::QualifiedPrerequisite},
	{TEXT("EnteredGatePrerequisite"), ECase::EnteredGatePrerequisite},
	{TEXT("HiddenDeactivationInput"), ECase::HiddenDeactivationInput},
	{TEXT("HoldDeactivationHandoff"), ECase::HoldDeactivationHandoff},
	{TEXT("HoldDeactivationForwardBypass"), ECase::HoldDeactivationForwardBypass},
	{TEXT("HoldDeactivationForwardParked"), ECase::HoldDeactivationForwardParked},
	{TEXT("DeactivationDoesNotQualifyAsOutcome"), ECase::DeactivationDoesNotQualifyAsOutcome},
	{TEXT("HoldDeactivationGroupBypass"), ECase::HoldDeactivationGroupBypass},
	{TEXT("HoldDeactivationGroupParked"), ECase::HoldDeactivationGroupParked},
	{TEXT("RefusedActivationKeepsProgressContext"), ECase::RefusedActivationKeepsProgressContext},
	{TEXT("GiveStartsWithFreshContext"), ECase::GiveStartsWithFreshContext},
	{TEXT("StepCancelledInStarted"), ECase::StepCancelledInStarted},
};

const FExample DeliveryCases[] =
{
	{TEXT("ReentrantDeferredEntry"), ECase::ReentrantDeferredEntry},
	{TEXT("CaptureReplaysHeldEntryOnce"), ECase::CaptureReplaysHeldEntryOnce},
	{TEXT("DeferredOwnerRemovedDuringPublish"), ECase::DeferredOwnerRemovedDuringPublish},
	{TEXT("DeferredOwnerCancelledDuringPublish"), ECase::DeferredOwnerCancelledDuringPublish},
	{TEXT("CaptureWhileStartedAddsHold"), ECase::CaptureWhileStartedAddsHold},
	{TEXT("RefusalCallbackCanCancel"), ECase::RefusalCallbackCanCancel},
	{TEXT("EndRunCancelsReplayBatch"), ECase::EndRunCancelsReplayBatch},
	{TEXT("EndRunCancelsRootEntry"), ECase::EndRunCancelsRootEntry},
	{TEXT("EndRunCancelsContainerEntry"), ECase::EndRunCancelsContainerEntry},
	{TEXT("EndRunCancelsContainerEntryFromTarget"), ECase::EndRunCancelsContainerEntryFromTarget},
};

const FExample CheckpointCases[] =
{
	{TEXT("DeferredEntryRoundTrip"), ECase::DeferredEntryRoundTrip},
	{TEXT("DeferredEntryLegacy"), ECase::DeferredEntryLegacy},
	{TEXT("CancelledEntry"), ECase::CancelledEntry},
	{TEXT("HeldEntryOrder"), ECase::HeldEntryOrder},
	{TEXT("CaptureWaitsForRelease"), ECase::CaptureWaitsForRelease},
	{TEXT("CaptureWaitsForRestore"), ECase::CaptureWaitsForRestore},
	{TEXT("DeferredCompletionSave"), ECase::DeferredCompletionSave},
	{TEXT("DeferredCompletionAfterRename"), ECase::DeferredCompletionAfterRename},
	{TEXT("DeferredCompletionAfterRenameInQuestlinePath"), ECase::DeferredCompletionAfterRenameInQuestlinePath},
	{TEXT("CaptureWaitsForBlockAndDeactivate"), ECase::CaptureWaitsForBlockAndDeactivate},
	{TEXT("DeferredCompletionAfterFinalProgress"), ECase::DeferredCompletionAfterFinalProgress},
};

const FExample ImportedRootsCases[] =
{
	{TEXT("ImportedRootsOwnTheirSaveState"), ECase::ImportedRootsOwnTheirSaveState},
	{TEXT("ImportedRootsLegacyForward"), ECase::ImportedRootsLegacyForward},
	{TEXT("ImportedRootsLegacyReverse"), ECase::ImportedRootsLegacyReverse},
	{TEXT("ImportedRootsLegacyAutomatic"), ECase::ImportedRootsLegacyAutomatic},
	{TEXT("ImportedRootsLegacyMixed"), ECase::ImportedRootsLegacyMixed},
};

// All scenarios use the same two sources. Each contract owns its setup beyond that point.
struct FEntryGraph
{
	FAutomationTestBase& Verify;
	const ECase Mode;
	const FString Format;
	const FString UniqueID = TEXT("EntryRouting_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString PackageName = TEXT("/Game/SimpleQuestAutomation/") + UniqueID + TEXT("/QL_EntryRouting");
	FCompileFixture Fixture{*PackageName};
	FGameplayTag EnteredOutcome, DeactivatedOutcome;
	const FScopedFixtureGameplayTags FixtureTags{TEXT("SimpleQuest"), TEXT("SimpleQuest"), {
		{EnteredOutcome, TEXT("SimpleQuest.Outcome.Entered")}, {DeactivatedOutcome, TEXT("SimpleQuest.Outcome.Deactivated")}
	}};
	FGameplayTag Solved;
	UEdGraph* Root = nullptr;
	UEdGraph* Inner = nullptr;
	UQuestlineNode_Quest* Receiver = nullptr;
	UQuestlineNode_Quest* First = nullptr;
	UQuestlineNode_Quest* Second = nullptr;
	UQuestlineNode_Quest* Third = nullptr;
	UQuestlineNode_Entry* Entry = nullptr;
	UQuestlineNode_Step* Target = nullptr;
	UEdGraphPin* OriginalPin = nullptr;
	UEdGraphPin* TargetInput = nullptr;
	UQuestlineNode_Step* DeferredStep = nullptr;

	FEntryGraph(FAutomationTestBase& Test, const FExample& Example)
		: Verify(Test), Mode(Example.Mode), Format(Example.Format)
	{
		Fixture.Graph->SetQuestlineID(Mode == ECase::DeferredCompletionAfterRenameInQuestlinePath ? TEXT("Path") : UniqueID);
	}

	static UQuestlineNode_Entry* EntryOf(UEdGraph* Graph)
	{
		TArray<UQuestlineNode_Entry*> Entries;
		Graph->GetNodesOfClass(Entries);
		return Entries.Num() == 1 ? Entries[0] : nullptr;
	}

	static bool Wire(UEdGraphNode* From, FName Output, UEdGraphNode* To, FName Input = TEXT("Activate"))
	{
		return From && To && From->GetSchema()->TryCreateConnection(From->FindPin(Output, EGPD_Output), To->FindPin(Input, EGPD_Input));
	}

	inline bool Import() const { return ExecuteEntryMenu(*Entry, TEXT("ImportOutcomePins")); }
	FGameplayTag TagOf(const TCHAR* Path) const
	{
		return FGameplayTag::RequestGameplayTag(FName(Fixture.Graph->GetCompiledIdentityTag().ToString() + TEXT(".") + Path));
	}

	auto ActiveStep(const UWorld& World, const TCHAR* Path) const
	{
		return USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(&World, TagOf(Path));
	}

	UEdGraphPin* PinFor(const UQuestlineNode_Quest& Source) const
	{
		const auto* Signal = Entry->IncomingSignals.FindByPredicate([&](const FIncomingSignalPinSpec& Spec)
		{
			return Spec.SourceNodeGuid == Source.QuestGuid;
		});
		return Signal ? Entry->FindActiveOutcomePin(*Signal) : nullptr;
	}

	UQuestlineNode_Quest* AddSource(const TCHAR* Label, bool bRouteToReceiver = true)
	{

		const bool bThroughForward = Mode == ECase::LinkedPlacementsThroughForward;
		const bool bHeld = Mode == ECase::HeldEntryOrder;
		const bool bGive = Mode == ECase::GiveStartsWithFreshContext;
		auto* Source = AddNode<UQuestlineNode_Quest>(*Root);
		Source->NodeLabel = FText::FromString(Label);
		auto* Level = Source->GetInnerGraph();
		auto* Work = AddNode<UQuestlineNode_Step>(*Level);
		Work->NodeLabel = FText::FromString(TEXT("Work"));
		// The replay case emits Solved and records a path fact for it. The compiler
		// discovers native outcomes from the objective's GetPossibleOutcomes().
		Work->ObjectiveClass = Mode == ECase::OutcomeToDeactivate
			? UQuestEditingObjectiveProbe::StaticClass() : UCountingQuestObjective::StaticClass();
		auto* Exit = AddNode<UQuestlineNode_Exit>(*Level);
		Exit->OutcomeTag = Solved;
		Source->RebuildOutcomePinsFromInnerGraph();
		if (!Wire(EntryOf(Root), TEXT("Entered"), Source) || !Wire(EntryOf(Level), TEXT("Entered"), Work)
			|| !Wire(Work, TEXT("Any Outcome"), Exit, TEXT("Outcome"))) return static_cast<UQuestlineNode_Quest*>(nullptr);
		if (!bRouteToReceiver) return Source;
		const bool bUseForward = bThroughForward || (bHeld && FCString::Strcmp(Label, TEXT("SecondSource")) == 0)
			|| (bGive && FCString::Strcmp(Label, TEXT("FirstSource")) == 0);
		if (!bUseForward) return Wire(Source, Solved.GetTagName(), Receiver) ? Source : nullptr;

		auto* Relay = AddNode<UQuestlineNode_AddFact>(*Root);
		return Wire(Source, Solved.GetTagName(), Relay, TEXT("Enter")) && Wire(Relay, TEXT("Forward"), Receiver) ? Source : nullptr;
	}

	inline bool Build()
	{
		const bool bEntered = Mode == ECase::EnteredRoundTrip;
		const bool bDeactivated = Mode == ECase::DeactivatedOutput || Mode == ECase::DeactivatedLegacy || Mode == ECase::UnavailableWireDestination;
		const bool bCancelled = Mode == ECase::CancelledEntry;
		Solved = bEntered ? EnteredOutcome : bDeactivated ? DeactivatedOutcome
			: FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
		Root = Fixture.Graph->QuestlineEdGraph.Get();
		Receiver = AddNode<UQuestlineNode_Quest>(*Root);
		Receiver->NodeLabel = FText::FromString(TEXT("Receiver"));
		First = AddSource(TEXT("FirstSource"));
		Second = AddSource(TEXT("SecondSource"));
		Third = bCancelled ? AddSource(TEXT("ThirdSource")) : nullptr;
		Inner = Receiver->GetInnerGraph();
		Entry = EntryOf(Inner);
		Target = AddNode<UQuestlineNode_Step>(*Inner);
		Target->NodeLabel = FText::FromString(TEXT("Target"));
		Target->ObjectiveClass = UCountingQuestObjective::StaticClass();
		if (!Verify.TestTrue(TEXT("Import two sources with the same outcome"), First && Second && Entry && Import())) return false;
		TargetInput = Target->FindPinChecked(TEXT("Activate"));
		OriginalPin = PinFor(*First);
		return Verify.TestNotNull(TEXT("The first route has a pin"), OriginalPin);
	}

	inline bool Connect()
	{
		return Verify.TestTrue(TEXT("Wire only the first source's outcome to Target"), OriginalPin &&
			Inner->GetSchema()->TryCreateConnection(OriginalPin, TargetInput));
	}

	UQuestlineNode_Step* AddCountingStep(const TCHAR* Label) const
	{
		auto* Step = AddNode<UQuestlineNode_Step>(*Inner);
		Step->NodeLabel = FText::FromString(Label);
		Step->ObjectiveClass = UCountingQuestObjective::StaticClass();
		return Step;
	}
};

inline void Register(TConstArrayView<FExample> Examples, TArray<FString>& Names, TArray<FString>& Commands)
{
	for (const auto& Example : Examples)
	{
		Names.Add(Example.Label);
		Commands.Add(Example.Label);
	}
}

template<typename TScenario>
bool Run(FAutomationTestBase& Test, TConstArrayView<FExample> Examples, const FString& Label)
{
	const auto* Example = Examples.FindByPredicate([&](const FExample& Item) { return Label == Item.Label; });
	if (!Test.TestNotNull(TEXT("The scenario has a registered setup"), Example)) return false;
	TScenario Scenario(Test, *Example);
	return Scenario.Build() && Scenario.Check();
}
}

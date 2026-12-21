// SPDX-License-Identifier: MIT
#pragma once

namespace QuestGraphEditingTests
{
	inline bool ExecuteEntryMenu(UQuestlineNode_Entry& Entry, FName Action)
	{
		auto* Menu = NewObject<UToolMenu>();
		auto* Context = NewObject<UGraphNodeContextMenuContext>(Menu);
		Context->Init(Entry.GetGraph(), &Entry, nullptr, false);
		Entry.GetNodeContextMenuActions(Menu, Context);
		const auto Widget = UToolMenus::Get()->GenerateWidget(Menu);
		if (Widget->GetType() != TEXT("SMultiBoxWidget")) return false;
		for (const auto& Block : StaticCastSharedRef<SMultiBoxWidget>(Widget)->GetMultiBox()->GetBlocks())
		{
			if (Block->GetExtensionHook() == Action) return Block->GetDirectActions().Execute();
		}
		return false;
	}

	// Drive the same nested property handle as the Entry Details panel, with its real transaction.
	class FEntryExposureHandle final : public IDetailCustomization
	{
	public:
		FEntryExposureHandle(int32 InIndex, TSharedPtr<IPropertyHandle>& InHandle) : Index(InIndex), Handle(InHandle) {}

		virtual void CustomizeDetails(IDetailLayoutBuilder& Layout) override
		{
			const auto Array = Layout.GetProperty(GET_MEMBER_NAME_CHECKED(UQuestlineNode_Entry, IncomingSignals))->AsArray();
			if (Array) Handle = Array->GetElement(Index)->GetChildHandle(GET_MEMBER_NAME_CHECKED(FIncomingSignalPinSpec, bExposed));
		}

	private:
		int32 Index;
		TSharedPtr<IPropertyHandle>& Handle;
	};

	inline bool SetEntryExposure(UQuestlineNode_Entry& Entry, const FGuid& Source, bool bExposed)
	{
		const int32 Index = Entry.IncomingSignals.IndexOfByPredicate([&Source](const FIncomingSignalPinSpec& Spec)
		{
			return Spec.SourceNodeGuid == Source;
		});
		if (Index == INDEX_NONE) return false;
		TSharedPtr<IPropertyHandle> Handle;
		FDetailsViewArgs Args;
		Args.bUpdatesFromSelection = false;
		auto& Properties = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
		const auto View = Properties.CreateDetailView(Args);
		View->RegisterInstancedCustomPropertyLayout(Entry.GetClass(), FOnGetDetailCustomizationInstance::CreateLambda([Index, &Handle]
		{
			return MakeShared<FEntryExposureHandle>(Index, Handle);
		}));
		View->SetObject(&Entry);
		return Handle && Handle->SetValue(bExposed) == FPropertyAccess::Success && Entry.IncomingSignals[Index].bExposed == bExposed;
	}

	inline bool PlaysEntryRoute(FAutomationTestBase& Test, UQuestlineGraph& Graph, FGameplayTag Outcome, bool bFirstSource, bool bExpectTarget,
		const FString& Placement = FString(), const TCHAR* OtherPlacement = nullptr,
		bool bExpectOrdinaryEntry = false, const TCHAR* TargetPath = TEXT("Receiver.Target"))
	{
		const QuestTestFixtures::FQuestWorld Game;
		UWorld* World = Game.World;
		if (!Test.TestNotNull(TEXT("A standalone game world is available"), World)) return false;

		auto Active = [&](const TCHAR* Leaf)
		{
			const FName Name(Graph.GetCompiledIdentityTag().ToString() + TEXT(".") + Placement + Leaf);
			return USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(World, FGameplayTag::RequestGameplayTag(Name, false));
		};
		USimpleQuestBlueprintLibrary::StartQuestline(World, &Graph);
		auto* Objective = Active(bFirstSource ? TEXT("FirstSource.Work") : TEXT("SecondSource.Work"));
		if (!Test.TestTrue(TEXT("The selected source is active, and Target is waiting"), Objective && !Active(TargetPath))
			|| !Test.TestTrue(TEXT("Complete the selected source"), CompleteInstance(Objective, Outcome)))
		{
			return false;
		}
		if (bExpectOrdinaryEntry)
		{
			Test.TestNotNull(TEXT("The ordinary Entered route starts independently of the named outcome"),
				Active(TEXT("Receiver.Ordinary")));
		}
		if (OtherPlacement)
		{
			const FName Other(Graph.GetCompiledIdentityTag().ToString() + TEXT(".") + OtherPlacement + TEXT(".") + TargetPath);
			const auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
			const auto OtherTag = FGameplayTag::RequestGameplayTag(Other, false);
			Test.TestTrue(TEXT("There is no entry for the other contextual target"),
				OtherTag.IsValid() && State && !State->GetAllEntries().Contains(OtherTag));
		}
		return Test.TestEqual(bFirstSource ? TEXT("First source owns the wire when exposed") : TEXT("Second source never uses the first source's wire"),
			Active(TargetPath) != nullptr, bExpectTarget);
	}
}

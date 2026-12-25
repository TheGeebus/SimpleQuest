// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "SimpleCoreEditor.h"

#include "Debug/SimpleCorePIEDebugChannel.h"
#include "FactsPanel/FactsPanelRegistry.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "Modules/ModuleManager.h"
#include "SimpleCoreEditorLog.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/SFactsPanel.h"
#include "Widgets/SWorldStateFactsView.h"
#include "WorkspaceMenuStructure.h"
#include "WorkspaceMenuStructureModule.h"

#define LOCTEXT_NAMESPACE "FSimpleCoreEditorModule"

DEFINE_LOG_CATEGORY(LogSimpleCoreEditor);

namespace
{
    /** 
     * Set true when FCoreDelegates::OnExit fires. Read by SpawnFactsPanelTab's OnTabClosed handler to skip
     * the persisted-state cleanup during editor shutdown - docked tabs in the saved layout need their state
     * preserved for next-session restore; only user-initiated closes should wipe state. File-scope static so
     * the OnTabClosed lambda doesn't need to capture `this` (which would dangle if module unloads before the
     * tab destructs). 
     */
    bool GFactsPanelEditorShuttingDown = false;

    /** How many Facts Panels can be open at once. */
    constexpr int32 MaxFactsPanels = 8;

    /** The open panels, by number. An entry is empty while that panel is closed. File-scope for the same reason as above. */
    TWeakPtr<SDockTab> GFactsPanelTabs[MaxFactsPanels];

    /**
     * Every panel has a tab ID of its own, because the ID is all that a saved layout records about a tab. With one ID between
     * them, a restored panel could only guess which one it had been. The first keeps the original ID, so older layouts load.
     */
    FName GetFactsPanelTabId(const int32 PanelIndex)
    {
        return PanelIndex == 0
            ? FName(TEXT("SimpleCore.FactsPanel"))
            : FName(*FString::Printf(TEXT("SimpleCore.FactsPanel%d"), PanelIndex + 1));
    }

    /** The lowest-numbered panel that isn't open, or INDEX_NONE when they all are. */
    int32 FindUnusedFactsPanel()
    {
        for (int32 PanelIndex = 0; PanelIndex < MaxFactsPanels; ++PanelIndex)
        {
            if (!GFactsPanelTabs[PanelIndex].IsValid()) return PanelIndex;
        }
        return INDEX_NONE;
    }
}

const FName FSimpleCoreEditorModule::WorldStateViewId(TEXT("SimpleCore.WorldState"));

void FSimpleCoreEditorModule::StartupModule()
{
    PIEDebugChannel = MakeUnique<FSimpleCorePIEDebugChannel>();
    PIEDebugChannel->Initialize();

    OnExitHandle = FCoreDelegates::OnExit.AddLambda([]()
    {
        GFactsPanelEditorShuttingDown = true;
    });

    // Register the WorldState facts view with the generic facts-panel registry. Each SFactsPanel instance gets its own
    // SWorldStateFactsView via this factory, so per-panel filter / scroll state stays isolated across docked panels.
    FFactsPanelRegistry::Get().RegisterView(
        WorldStateViewId,
        LOCTEXT("WorldStateViewName", "World State"),
        [](FName PanelPersistenceKey) -> TSharedRef<SWidget> { return SNew(SWorldStateFactsView).PanelPersistenceKey(PanelPersistenceKey); });

    // Nomad tab under Window > Developer Tools. Designers can dock several panels showing different registries
    // side-by-side, so choosing the menu entry again opens another one: the reuse method runs first, and when panel 1 is
    // already open it opens the first unused panel instead. With all of them open, it brings panel 1 forward.
    FGlobalTabmanager::Get()->RegisterNomadTabSpawner(
        GetFactsPanelTabId(0),
        FOnSpawnTab::CreateRaw(this, &FSimpleCoreEditorModule::SpawnFactsPanelTab, 0))
        .SetDisplayName(LOCTEXT("FactsPanelTabTitle", "Facts Panel"))
        .SetTooltipText(LOCTEXT("FactsPanelTabTooltip", "Shows world state facts live during play, plus any views other plugins add. Open it again for another panel."))
        .SetGroup(WorkspaceMenu::GetMenuStructure().GetDeveloperToolsDebugCategory())
        .SetMenuType(ETabSpawnerMenuType::Enabled)
        .SetReuseTabMethod(FOnFindTabToReuse::CreateLambda([](const FTabId&) -> TSharedPtr<SDockTab>
        {
            const TSharedPtr<SDockTab> FirstPanel = GFactsPanelTabs[0].Pin();
            if (!FirstPanel.IsValid()) return nullptr;

            const int32 UnusedIndex = FindUnusedFactsPanel();
            if (UnusedIndex == INDEX_NONE) return FirstPanel;

            // Asked of the window panel 1 is in, so a panel that was docked there before reopens in the same place.
            const TSharedPtr<FTabManager> FirstPanelTabManager = FirstPanel->GetTabManagerPtr();
            const TSharedRef<FTabManager> TabManager = FirstPanelTabManager.IsValid()
                ? FirstPanelTabManager.ToSharedRef()
                : StaticCastSharedRef<FTabManager>(FGlobalTabmanager::Get());
            return TabManager->TryInvokeTab(GetFactsPanelTabId(UnusedIndex));
        }));

    // The other panels stay out of the menu. They are registered so that a saved layout can reopen each one by its own ID.
    for (int32 PanelIndex = 1; PanelIndex < MaxFactsPanels; ++PanelIndex)
    {
        FGlobalTabmanager::Get()->RegisterNomadTabSpawner(
            GetFactsPanelTabId(PanelIndex),
            FOnSpawnTab::CreateRaw(this, &FSimpleCoreEditorModule::SpawnFactsPanelTab, PanelIndex))
            .SetDisplayName(LOCTEXT("FactsPanelTabTitle", "Facts Panel"))
            .SetMenuType(ETabSpawnerMenuType::Hidden);
    }

    UE_LOG(LogSimpleCoreEditor, Display, TEXT("FSimpleCoreEditorModule::StartupModule - PIE debug channel initialized, WorldState facts view registered, Facts Panel tab registered"));
}

void FSimpleCoreEditorModule::ShutdownModule()
{
    if (OnExitHandle.IsValid())
    {
        FCoreDelegates::OnExit.Remove(OnExitHandle);
        OnExitHandle.Reset();
    }
    
    if (FSlateApplication::IsInitialized())
    {
        for (int32 PanelIndex = 0; PanelIndex < MaxFactsPanels; ++PanelIndex)
        {
            FGlobalTabmanager::Get()->UnregisterNomadTabSpawner(GetFactsPanelTabId(PanelIndex));
        }
    }

    FFactsPanelRegistry::Get().UnregisterView(WorldStateViewId);

    if (PIEDebugChannel.IsValid())
    {
        PIEDebugChannel->Shutdown();
        PIEDebugChannel.Reset();
    }

    UE_LOG(LogSimpleCoreEditor, Display, TEXT("FSimpleCoreEditorModule::ShutdownModule - Facts Panel tab unregistered, WorldState view deregistered, PIE debug channel torn down"));
}

FSimpleCorePIEDebugChannel* FSimpleCoreEditorModule::GetPIEDebugChannel()
{
    if (FSimpleCoreEditorModule* Module = FModuleManager::GetModulePtr<FSimpleCoreEditorModule>("SimpleCoreEditor"))
    {
        return Module->PIEDebugChannel.Get();
    }
    return nullptr;
}

TSharedRef<SDockTab> FSimpleCoreEditorModule::SpawnFactsPanelTab(const FSpawnTabArgs& Args, int32 PanelIndex)
{
    // Layouts saved before each panel had its own tab ID list panel 1's ID once for every panel. Give each repeat the next
    // unused number, so those layouts still open all their panels.
    if (GFactsPanelTabs[PanelIndex].IsValid())
    {
        const int32 UnusedIndex = FindUnusedFactsPanel();
        if (UnusedIndex != INDEX_NONE) { PanelIndex = UnusedIndex; }
    }

    const FName PersistenceKey = FName(*FString::Printf(TEXT("Panel_%d"), PanelIndex + 1));

    UE_LOG(LogSimpleCoreEditor, Log, TEXT("FSimpleCoreEditorModule::SpawnFactsPanelTab : tab '%s' opened as '%s'"),
        *Args.GetTabId().ToString(), *PersistenceKey.ToString());

    TSharedRef<SFactsPanel> Panel = SNew(SFactsPanel)
        .PersistenceKey(PersistenceKey)
        .FallbackViewID(WorldStateViewId);

    TSharedRef<SDockTab> Tab = SNew(SDockTab)
        .TabRole(ETabRole::NomadTab)
        .Label_Lambda([Panel]() { return Panel->GetActiveViewLabel(); })
        .OnTabClosed_Lambda([PersistenceKey, PanelIndex](TSharedRef<SDockTab>)
        {
            GFactsPanelTabs[PanelIndex].Reset();

            // Clear the panel's saved settings when the user closes it, so the next panel to get this key starts at
            // FallbackViewID (WorldState) rather than inheriting them. Skip during editor shutdown - docked panels
            // need their settings when the layout is restored next session.
            if (GFactsPanelEditorShuttingDown) return;

            SFactsPanel::ClearSavedSettings(PersistenceKey);
        })
        [
            Panel
        ];

    GFactsPanelTabs[PanelIndex] = Tab;
    return Tab;
}

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FSimpleCoreEditorModule, SimpleCoreEditor)
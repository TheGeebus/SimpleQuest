# Editor tools

*Part of the [SimpleCore documentation](../README.md#documentation).*

## The Facts Panel

Open **Window > Developer Tools > Debug > Facts Panel**. The **World State** view lists every fact and its count, and updates while you play.

- Filter by tag with the search box, and click a column to sort.
- Right-click selected rows to copy them as a list of tags, as a tag container you can paste into a property, or as rows for a spreadsheet.
- When you stop playing, the last state stays on screen. The session list goes back through earlier play sessions, up to 50, until you close the editor.
- With several players in one editor, the panel shows the server's facts, not a client's.

Open the panel again from the menu for another one, up to eight. Each remembers its own view.

### Adding your own view

An editor module can add a view to the panel's list. It needs `SimpleCoreEditor` in its `Build.cs`:

```cpp
#include "FactsPanel/FactsPanelRegistry.h"

void FMyGameEditorModule::StartupModule()
{
    FFactsPanelRegistry::Get().RegisterView(
        TEXT("MyGame.Inventory"),
        NSLOCTEXT("MyGame", "InventoryView", "Inventory"),
        [](FName PanelPersistenceKey) -> TSharedRef<SWidget> { return SNew(SMyInventoryView); });
}

void FMyGameEditorModule::ShutdownModule()
{
    FFactsPanelRegistry::Get().UnregisterView(TEXT("MyGame.Inventory"));
}
```

The function is called each time a panel shows your view, and returns a new widget. To remember settings separately for each panel, save them in the `FactsPanel` section of `GEditorPerProjectIni` as `<PanelPersistenceKey>.<YourSetting>`. Closing the panel clears them.

The World State view is a working example, in `SWorldStateFactsView.cpp`. Its table, `SColumnTableView`, is in a public header and handles sorting, filtering, column widths, and copying for any kind of row.

---

## Logging

SimpleCore logs to `LogSimpleCore`. Set its level in **Project Settings > Plugins > Simple Core**. A change applies at once.

| Level            | What it adds                                                                     |
|------------------|----------------------------------------------------------------------------------|
| **Verbose**      | Each subscribe and unsubscribe, each C++ publish, and each change to a fact      |
| **Very Verbose** | Every publish, including those from Blueprint                                    |

If a handler isn't being called, set Verbose and check that the tag you subscribed to is the published tag or one above it.

---

## Finding what marked an asset as changed

When an asset asks to be saved and you don't know why, run this in the console:

```
SimpleCore.TraceAssetDirty MyAssetName
```

Every time something marks a package with that text in its path as changed, the log shows the call stack. It works for any asset, not only SimpleCore's. Run the command without a name to stop.

---

## Tests

SimpleCore's automation tests are in **Window > Developer Tools > Session Frontend**, on the Automation tab, under `SimpleCore`.

If you write tests that need gameplay tags of their own, `FScopedFixtureGameplayTags` registers them for one test and removes them when it ends, so they don't show up in your project's tag pickers. Its header, `ScopedFixtureGameplayTags.h`, explains how to use it.

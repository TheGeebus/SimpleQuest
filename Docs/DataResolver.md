# Data Resolver

*Part of the [SimpleQuest documentation](../README.md#documentation).*

Progression data lives in `.uasset` graphs, and binary assets don't diff, don't merge, and don't open in the tools narrative and design teams already use. The Data Resolver moves that data in and out of plain text without giving up the graph as the source of truth for structure.

## Export, import, and re-import

**Export** writes a questline to a folder of flat tables - one per node type, plus a single `edges` table holding every connection as `{from, type, to}`. Routing, nesting, and prerequisite wiring are one primitive underneath, so one edge table describes all three. The output is text: diffable in a pull request, editable in a spreadsheet, greppable.

**Import** reads that folder back. The round trip is lossless - the same questline compiles to the same tags - which is what makes the format safe to hand to someone who will edit it by hand.

**In-place re-import** applies external edits to a questline that already exists. Each row is matched to its node by the row's key, not by where the row sits in the table. This is the case a real pipeline needs: a designer edits values in a spreadsheet, and each edit lands on its node in the existing asset. Node positions aren't in the tables, so the graph layout stays as you arranged it, and a blank cell keeps the node's current value unless a Mapping says otherwise.

### Reconnecting custom nodes

When an in-place edit creates or changes a custom node and connects a new wire to it, the planner needs the future pins at both ends. If the node can safely build pins on a temporary object without side effects, opt in with `UCLASS(meta=(QuestPreviewPins))`. Otherwise apply the property changes separately, then preview the connections with the updated pins. Editing an existing node without adding a wire does not require this opt-in.

## Nothing is written until you ask

In-place re-import always produces a **plan** first - a read-only account of every node it would update, create, or orphan, every property that would change with its before and after values, and every wire it would add or remove. Applying is a separate, deliberate step.

The plan also states what it won't do. A row that would change a node's class is a structural change, and those are **refused rather than half-performed** - the safe version of that edit is a rebuild, not a patch. A wire that would cross a container boundary is refused too. Each refusal names the row or wire and the reason. Moving a node to a different container is allowed: the node keeps its identity, its properties, its position, and, if it is a container, everything inside it. An apply that does run is a single transaction: one undo reverses all of it, deletions included.

## Reading a studio's own data

A round trip through SimpleQuest's own export assumes SimpleQuest's table shape. Most studios already have their own, so the resolver takes a **Mapping** - a `UQuestImportMapping` data asset - that teaches it to read a foreign layout with nobody reformatting a file:

- **Row kinds** — which column distinguishes rows, and which value in it means which node type.
- **Column bindings** — which source column feeds which node property, *picked* from the columns in a real sample file rather than typed by hand.
- **Absent-field policy** — per binding, what a blank cell means: preserve the current value, reset to the class default, or refuse the import outright.
- **Wiring** — which columns express relationships, and what verb each one carries.

A mapping is an asset, so it's authored once, versioned, and reused by every import that speaks the same dialect. Mapping authoring lives in that asset's details panel.

## Sources and formats

A source can be a **folder of files** or an **in-engine DataTable** - both are first-class, and one unchanged mapping reads either. Shipped file formats are **TSV** and **JSON**.

Formats are a registered seam, not a fixed list. Implement `ISimpleQuestDataFormat`, register it from your editor module, and your format works everywhere the shipped ones do:

```c++
    class FMyFormat : public ISimpleQuestDataFormat
    {
        virtual bool ReadBundle(const TMap<FString, FString>& Files, FQuestDataBundle& OutBundle) override;
        virtual bool WriteBundle(const FQuestDataBundle& Bundle, TMap<FString, FString>& OutFiles) override;
        virtual FString FormatName() const override { return TEXT("MyFormat"); }
    };
```

A format serializes text; it does not touch disk. Both maps are keyed by bare file name, the folder half is handled for you, and files are gathered by `FileExtension()`, which defaults to the lowercased format name. Both directions are optional - a read-only provider implements `ReadBundle` and leaves `WriteBundle` alone, and the base reports the unsupported direction honestly rather than failing obscurely. A provider owns parsing, framing, and escaping, and needs to know nothing about quests; structural validity is checked downstream. Import/export symmetry is the provider's own contract, and `SimpleQuest.RoundTrip` below is how to test it.

### *"Do I use a Mapping asset or a format provider?"*

It depends on what doesn't fit. If your data is already TSV, JSON, or a DataTable, a Mapping asset finishes the job by naming which of your columns is which. Anything else - XML, YAML, a studio's own exporter - needs a format provider first: until something can read the file, there are no columns to map.

## Driving it today

The pipeline is complete and exercised end to end, driven by console commands - which is how the backend was proven before any UI existed:

| Command                                                         | Purpose                                                     |
|-----------------------------------------------------------------|-------------------------------------------------------------|
| `SimpleQuest.ExportQuestline <asset>`                           | Write a questline out to a table folder                     |
| `SimpleQuest.ImportQuestline <folder> <destpackage>`            | Build a new questline asset from tables                     |
| `SimpleQuest.ImportQuestline <folder> --in-place=<asset>`       | Plan against an existing asset; add `--apply` to perform it |
| `SimpleQuest.ImportQuestline <destpackage> --datatable=<asset>` | Use an in-engine DataTable as the source                    |
| `SimpleQuest.EnumerateSourceColumns <folder>`                   | List the columns a source exposes                           |
| `SimpleQuest.RoundTrip <asset> <destpackage>`                   | Export, import, re-export and diff - proves a format's symmetry |

Add `--format=<name>` to select a registered format - otherwise the project's **Default Import Format** applies (Project Settings > Plugins > SimpleQuest; TSV out of the box) - and `--mapping=<asset>` to apply a mapping. Everything above is also reachable from the editor: Export and Import on the questline graph editor toolbar, and a dockable **Source Data** panel showing the same plan the console prints - hover a row to highlight the node it describes, double-click to navigate to it.

## Gating it in CI

The plan the panel shows can also run with no editor session, across a whole tree of exported data at once - which is the form a build server needs.

```
UnrealEditor-Cmd.exe <project>.uproject -run=QuestPlanScan -Root=<dir> [-OutputJson=<path>] [-FailOn=refusals|differences]
```

`-Root` is walked **recursively** for export markers, so one invocation covers every corpus beneath it and pays for a single editor start rather than one per questline. `Saved/` and `Intermediate/` are skipped. Exit codes match the stale-tag scanner: `0` nothing to report, `1` findings, `2` the run could not complete - which includes finding no markers at all, because a gate that checked nothing must not report success. As with the stale-tag scanner, the exit code is the scan's own: an error logged elsewhere in the process does not change it.

`-FailOn` decides what fails a build. `refusals` (the default) fails only when a corpus genuinely cannot be applied; `differences` also fails when a corpus and its asset merely disagree, which is the right setting when your files are the source of truth and the assets are expected to match them.

The JSON is a **stable artifact rather than a formatted log**: field names and collection ordering are fixed, so two runs over unchanged data produce byte-identical files and diffing this commit's run against the last is signal rather than churn. Each plan names both ends - the questline, and the corpus folder it came from relative to `-Root` - alongside its status, counts, refusals, warnings and per-node property changes.

A corpus whose questline doesn't exist yet reports `validated` rather than failing: the source is read and checked on its own terms, which is a different answer from "the asset already matches it". Wrapper scripts are at `Scripts/RunQuestPlanScan.bat` and `Scripts/RunQuestPlanScan.sh`.

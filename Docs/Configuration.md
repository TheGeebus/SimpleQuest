# Configuration

*Part of the [SimpleQuest documentation](../README.md#documentation).*

**Project Settings > Plugins > Simple Quest** — runtime quest manager class plus per-channel log verbosity dials.

**Project Settings > Plugins > Simple Core** — `LogSimpleCore` verbosity dial.

**Editor Preferences > Plugins > Simple Quest Visuals** — wire, pin, node title, and debug-highlight colors used by the questline graph editor. Per-developer; not committed to source control.

**Log verbosity** — SimpleQuest's logging is split into six channels for independent dial control:

| Channel                      | Coverage                                                                                         |
|------------------------------|--------------------------------------------------------------------------------------------------|
| `LogSimpleQuest`             | Module startup, settings, debug overlay, and anything not covered by a specialized channel below |
| `LogSimpleQuestActivation`   | Quest activation flow - starts, chain advancement, deactivation                                  |
| `LogSimpleQuestSubscription` | Component and Blueprint subscriptions; catch-up event delivery                                   |
| `LogSimpleQuestCompiler`     | Graph compile output, native tag registration, tag rename propagation                            |
| `LogSimpleQuestResolver`     | Import/export pipeline - reading and writing external tables, column mapping, in-place re-import |
| `LogSimpleQuestState`        | Quest history recording - resolutions, entries, tag registrations                                |

SimpleCore logs under `LogSimpleCore`. Set verbosity per channel via the Project Settings pages above - changes apply live without editor restart. The `[Core.Log]` section in `DefaultEngine.ini` still works as a fallback for non-editor builds.

Log statements at `VeryVerbose` are stripped entirely in Shipping builds.

**Compiled tags INI** — the compiler persists registered Gameplay Tags to `Plugins/SimpleQuest/Config/Tags/SimpleQuestCompiledTags.ini` for startup availability before the Asset Registry finishes loading. This file is auto-generated; manual edits are overwritten on each compile. It lives in the plugin folder so adopters inherit the demo's compiled tags by copying the plugin in, zero-config.

**Authored tags INI** — the plugin ships a default tag set in `Plugins/SimpleQuest/Config/Tags/SimpleQuestAuthoredTags.ini` (the example activation groups, prereq rule groups, and named outcomes the demo content references). Your project's own gameplay tags should go in `<YourProject>/Config/Tags/*.ini` per standard UE convention - Unreal auto-scans the project's tag config directory. Edit the plugin's authored-tags file only if you're contributing to SimpleQuest itself; project-level edits won't be clobbered on plugin upgrade.

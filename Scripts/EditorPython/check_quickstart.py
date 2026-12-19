# SPDX-License-Identifier: MIT
"""QuickStart integration probe. Run in a dedicated UnrealEditor-Cmd process.

Enable PythonScriptPlugin and EditorScriptingUtilities. Pass -ExecutePythonScript=
with this script's absolute path. Default: check both Chapter 6 unblock buttons.
To check persistence across processes, run with -QuickStartWrite=<32 hex digits>
then -QuickStartRead=<same id> in a second process. Only four new test slots
are created. Retain them for comparison until both runs have been checked.
Require four 'CHECK PASS' lines and 'session finished' in the log, no 'CHECK FAIL'.
"""
import re
import time
import traceback

import unreal as ue


def report(*args):
    ue.log("HQ-REVIEW " + " ".join(map(str, args)))


def check(ok, *args):
    if not ok:
        raise RuntimeError(" ".join(map(str, args)))


def buttons(world):
    api = ue.SimpleQuestBlueprintLibrary
    actors = ue.GameplayStatics.get_all_actors_of_class(world, ue.Actor)
    controls = [a for a in actors if a.get_class().get_name() == "BP_BlockToggleButton_C"]
    check(len(controls) == 2, "Expected both Chapter 6 buttons", len(controls))
    for actor in controls:
        target = actor.get_editor_property("TargetTag")
        for source in (actor, world):
            api.clear_quest_blocked(world, target, ue.QuestEventPayload())
            api.set_quest_blocked(world, target, ue.QuestEventPayload(), False)
            before = api.is_quest_blocked(actor, target)
            if source == actor:
                actor.call_method("OnFocusChanged", (True,))
                try:
                    actor.call_method("RefreshState")
                    actor.call_method("HandleButtonPress")
                finally:
                    actor.call_method("OnFocusChanged", (False,))
            else:
                api.clear_quest_blocked(world, target, ue.QuestEventPayload())
            after = api.is_quest_blocked(actor, target)
            report("CHECK", "PASS" if before and not after else "FAIL", source.get_name(), before, after)


def service():
    world = worlds.get_game_world()
    owner = ue.GameplayStatics.get_game_instance(world)
    save = next(obj for obj in ue.ObjectIterator(ue.QuickStartSaveSubsystem) if obj.get_outer() == owner)
    return world, save


def slots(mode, run):
    core = ue.SimpleCoreBlueprintLibrary
    tag = ue.GameplayTag()
    tag.import_text('(TagName="SimpleQuest.Outcome.Solved")')
    for order, suffixes in (("F", ("", ".v2")), ("R", (".v2", ""))):
        for suffix in suffixes:
            name = f"HQ_pie_{run}_{order}{suffix}"
            value = 20 if suffix else 10
            world, save = service()
            core.clear_fact(world, tag)
            if mode == "Write":
                path = name + ".v2"
                check(not ue.GameplayStatics.does_save_game_exist(path, 0), "Slot in use", path)
                for _ in range(value):
                    core.add_fact(world, tag)
                check(core.get_fact_value(world, tag) == value, "Fixture", name)
                save.request_save(name)
                yield 1
                check(save.has_save(name) and ue.GameplayStatics.does_save_game_exist(path, 0), "Missing", name)
            else:
                check(save.has_save(name), "Missing", name)
                save.request_load(name)
                yield 3
                world, save = service()
                actual = core.get_fact_value(world, tag)
                check(actual == value, "Loaded", name, actual, "expected", value)
            report("CHECK PASS", mode, name, value, world.get_path_name())


def scenario():
    editor.editor_play_simulate()
    yield 4
    try:
        world = worlds.get_game_world()
        check(world and "/QuickStart/" in world.get_path_name(), "Open the QuickStart map first")
        option = re.search(r"-QuickStart(Write|Read)=([0-9a-f]{32})\b", ue.SystemLibrary.get_command_line())
        if option:
            yield from slots(*option.groups())
        else:
            buttons(world)
    finally:
        editor.editor_request_end_play()
    yield 1
    report("session finished")


def tick(_delta):
    global resume
    if time.monotonic() < resume:
        return
    resume = float("inf")
    try:
        resume = time.monotonic() + next(steps)
        return
    except StopIteration:
        pass
    except Exception:
        report("CHECK FAIL", traceback.format_exc().replace("\n", " | "))
    ue.unregister_slate_post_tick_callback(handle)
    ue.EditorPythonScripting.set_keep_python_script_alive(False)


editor = ue.get_editor_subsystem(ue.LevelEditorSubsystem)
worlds = ue.get_editor_subsystem(ue.UnrealEditorSubsystem)
steps = scenario()
resume = 0
ue.EditorPythonScripting.set_keep_python_script_alive(True)
handle = ue.register_slate_post_tick_callback(tick)

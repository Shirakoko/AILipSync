"""Render blind-review frames from the generated Taro QA sequences in UE."""

import json
import math
import os
import time
from collections import defaultdict
from pathlib import Path

import unreal


work = Path(os.environ.get("AILIPSYNC_QA_WORK") or (
    Path(unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_saved_dir())) / "AILipSync/QA"))
checklist = json.loads((work / "checklist.json").read_text(encoding="utf-8"))
scene_path = "/Game/AILipSync/Demo/Generated/QA"
editor = unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem)
world = editor.get_editor_world()
actors = unreal.get_editor_subsystem(unreal.EditorActorSubsystem)
sequencer = unreal.LevelSequenceEditorBlueprintLibrary
if not world or "L_LipSyncDemo" not in world.get_name():
    raise RuntimeError("Open the Taro demo map first.")
camera = next(actor for actor in actors.get_all_level_actors() if actor.actor_has_tag("AILipSyncDemoCamera"))
captures = work / "review_frames"
captures.mkdir(exist_ok=True)

# Positions depend only on the alignment, not the detector's verdict or anchor.
# Add a short post-onset reference frame after the candidate closure window.
plan = defaultdict(set)
for entry in checklist:
    lo, hi = entry["window_s"]
    inside = range(math.ceil(lo * 60 - 1e-8), math.floor(hi * 60 + 1e-8) + 1)
    after = round((entry["end_s"] + 0.055) * 60)
    plan[entry["sample_id"]].update([*inside, after])
jobs = iter((sample, frame) for sample, frames in plan.items() for frame in sorted(frames))
if not plan:
    raise RuntimeError("No aligned closure windows to render.")

target = unreal.RenderingLibrary.create_render_target2d(world, 640, 360, unreal.TextureRenderTargetFormat.RTF_RGBA8)
capture_actor = actors.spawn_actor_from_class(unreal.SceneCapture2D, camera.get_actor_location(),
                                               camera.get_actor_rotation(), transient=True)
capture = capture_actor.get_editor_property("capture_component2d")
capture.set_editor_property("texture_target", target)
capture.set_editor_property("fov_angle", 30.0)
capture.set_editor_property("capture_source", unreal.SceneCaptureSource.SCS_FINAL_COLOR_LDR)
capture.set_editor_property("capture_every_frame", False)
capture.set_editor_property("capture_on_movement", False)
state = {"phase": "seek", "sample": None, "file": None, "count": 0, "wait": 0,
         "deadline": time.monotonic() + 600}


def finish():
    unreal.unregister_slate_post_tick_callback(state["handler"])
    sequencer.close_level_sequence()
    capture.set_editor_property("texture_target", None)
    actors.destroy_actor(capture_actor)
    if os.environ.get("AILIPSYNC_QA_QUIT") == "1":
        unreal.SystemLibrary.execute_console_command(world, "QUIT_EDITOR")
    else:
        unreal.EditorPythonScripting.set_keep_python_script_alive(False)


def tick(_delta):
    try:
        if time.monotonic() > state["deadline"]:
            raise RuntimeError("Timed out capturing Taro review frames.")
        if state["wait"]:
            state["wait"] -= 1
            return
        if state["phase"] == "capture":
            capture.capture_scene()
            state["phase"] = "export"
            return
        if state["phase"] == "export":
            unreal.RenderingLibrary.export_render_target(world, target, captures.as_posix(), state["file"])
            if not (captures / state["file"]).is_file():
                raise RuntimeError("UE did not export " + state["file"])
            state["count"] += 1
            state["phase"] = "seek"
            return
        job = next(jobs, None)
        if job is None:
            unreal.log(f"AILipSync QA: rendered {state['count']} independent review frames.")
            finish()
            return
        sample, frame = job
        switching = sample != state["sample"]
        if switching:
            path = f"{scene_path}/LS_{sample}"
            sequence = unreal.load_asset(path)
            if not sequence or not sequencer.open_level_sequence(sequence):
                raise RuntimeError("Missing " + path + "; bake the prepared QA sequences first.")
            sequencer.pause()
            sequencer.set_lock_camera_cut_to_viewport(True)
            state["sample"] = sample
        seek = unreal.MovieSceneSequencePlaybackParams()
        seek.set_editor_property("time", frame / 60)
        seek.set_editor_property("position_type", unreal.MovieScenePositionType.TIME)
        seek.set_editor_property("update_method", unreal.UpdatePositionMethod.JUMP)
        sequencer.set_local_position(seek)
        state["file"] = f"{sample}_{frame:05}.png"
        state["phase"] = "capture"
        state["wait"] = 4 if switching else 1
    except Exception as exc:
        unreal.log_error(f"AILipSync QA: {exc}")
        finish()


unreal.EditorPythonScripting.set_keep_python_script_alive(True)
state["handler"] = unreal.register_slate_post_tick_callback(tick)

"""Render stills or matched video frames from generated QA sequences in UE."""

import json
import math
import os
import time
from collections import defaultdict
from pathlib import Path

import unreal


work = Path(os.environ.get("AILIPSYNC_QA_WORK") or (
    Path(unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_saved_dir())) / "AILipSync/QA"))
closure_capture = os.environ.get("AILIPSYNC_CLOSURE_CAPTURE")
video_mode = closure_capture == "video"
closure_mode = closure_capture in ("1", "video")
if closure_mode:
    report = "closure_summary.json" if (work / "closure_summary.json").is_file() else "closure_apply_summary.json"
    summary = json.loads((work / report).read_text(encoding="utf-8"))
    result = json.loads((work / "closure_preview_result.json").read_text(encoding="utf-8"))
    examples = summary["comparison_frames"]
    variants = ("original", "script", "model")
    if (summary["status"] not in ("trial_complete", "applied") or not examples
            or {item["sample_id"] for item in examples} != set(result["samples"])):
        raise RuntimeError("The closure preview result does not match the fitted comparison examples.")
    for sample in result["samples"].values():
        if ("error" in sample or not sample.get("non_target_curves_unchanged")
                or not all(sample[v].startswith("/Game/AILipSync/Generated/ClosurePilot/") for v in variants)):
            raise RuntimeError("Missing or unverified closure preview variants.")
    # Warm each sequence before recording its first frame, so the body pose and materials settle.
    if video_mode:
        video_clips = []
        for item in examples:
            baseline = json.loads((work / "bundles" / item["sample_id"] / "native_original.json").read_text(encoding="utf-8"))
            if item["fps"] != 60 or baseline["fps"] != 60:
                raise RuntimeError("Video capture needs 60 fps source curves.")
            # Sample at 30 fps, with parity chosen to retain the exact closure frame.
            center = item["closure"]
            start = max(center % 2, center - 36)
            end = min(len(baseline["frames"]), center + 48)
            count = (end - start) // 2
            if not 0 <= start <= center < start + 2 * count:
                raise RuntimeError("Video excerpt does not include the closure frame.")
            video_clips.append({**item, "start": start, "count": count})
        jobs = iter((clip["sample_id"], variant, frame, 60, save)
                    for clip in video_clips for variant in variants
                    for frame, save in [(max(0, clip["start"] - 1), False),
                                        *((clip["start"] + 2 * i, True) for i in range(clip["count"]))])
    else:
        jobs = iter((item["sample_id"], variant, frame, item["fps"], save)
                    for item in examples for variant in variants
                    for frame, save in ((item["closure"] - 1 if item["closure"] else 1, False),
                                        (item["closure"], True), (item["release"], True)) if frame is not None)
else:
    checklist = json.loads((work / "checklist.json").read_text(encoding="utf-8"))
    assets = unreal.EditorAssetLibrary.list_assets("/Game/AILipSync/Generated/QA",
                                                  recursive=False, include_folder=False)
    # Positions depend only on alignment, not the detector verdict.
    plan = defaultdict(set)
    for entry in checklist:
        lo, hi = entry["window_s"]
        inside = range(math.ceil(lo * 60 - 1e-8), math.floor(hi * 60 + 1e-8) + 1)
        after = round((entry["end_s"] + 0.055) * 60)
        plan[entry["sample_id"]].update([*inside, after])
    if not plan:
        raise RuntimeError("No aligned closure windows to render.")
    jobs = iter((sample, None, frame, 60, True) for sample, frames in plan.items() for frame in sorted(frames))
editor = unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem)
world = editor.get_editor_world()
actors = unreal.get_editor_subsystem(unreal.EditorActorSubsystem)
sequencer = unreal.LevelSequenceEditorBlueprintLibrary
if not world:
    raise RuntimeError("Open the character level first.")
cameras = [actor for actor in actors.get_all_level_actors() if actor.actor_has_tag("AILipSyncDemoCamera")]
if not cameras:
    cameras = [actor for actor in actors.get_all_level_actors() if isinstance(actor, unreal.CameraActor)]
if not cameras:
    raise RuntimeError("The open level has no camera.")
camera = cameras[0]
captures = work / ("closure_video_frames" if video_mode else "closure_frames" if closure_mode else "review_frames")
captures.mkdir(exist_ok=not video_mode)

target = unreal.RenderingLibrary.create_render_target2d(world, 640, 360, unreal.TextureRenderTargetFormat.RTF_RGBA8)
capture_actor = actors.spawn_actor_from_class(unreal.SceneCapture2D, camera.get_actor_location(),
                                               camera.get_actor_rotation(), transient=True)
capture = capture_actor.get_editor_property("capture_component2d")
capture.set_editor_property("texture_target", target)
capture.set_editor_property("fov_angle", 30.0)
capture.set_editor_property("capture_source", unreal.SceneCaptureSource.SCS_FINAL_COLOR_LDR)
capture.set_editor_property("capture_every_frame", False)
capture.set_editor_property("capture_on_movement", False)
state = {"phase": "seek", "sample": None, "file": None, "count": 0, "wait": 0, "prime_capture": False,
         "settle_until": time.monotonic() + 6.0 if closure_mode else 0,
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


def find_sequence(sample, variant):
    report = json.loads((work / "bundles" / sample / "review.qa.json").read_text(encoding="utf-8"))
    stem = "LS_" + sample
    candidates = [result["samples"][sample][variant]] if variant else assets
    for path in candidates:
        name = path.rsplit("/", 1)[-1].split(".", 1)[0]
        if not variant and name != stem and not name.startswith(stem + "_"):
            continue
        sequence = unreal.load_asset(path)
        if not sequence:
            continue
        for binding in sequence.get_bindings():
            for track in binding.get_tracks():
                for section in track.get_sections():
                    if isinstance(section, unreal.MovieSceneSkeletalAnimationSection):
                        animation = section.get_editor_property("params").get_editor_property("animation")
                        if animation and all(unreal.EditorAssetLibrary.get_metadata_tag(animation, tag).casefold()
                                             == report[key].casefold() for tag, key in
                                             (("AILipSync.AudioMD5", "audio_md5"), ("AILipSync.CurveMD5", "curve_md5"))):
                            return sequence
    raise RuntimeError(f"No baked sequence matches the audio and curves for {sample}.")


def tick(_delta):
    try:
        if time.monotonic() > state["deadline"]:
            raise RuntimeError("Timed out capturing Taro review frames.")
        if state["wait"]:
            state["wait"] -= 1
            return
        if time.monotonic() < state["settle_until"]:
            return
        if state["phase"] == "capture":
            capture.capture_scene()
            if state["prime_capture"]:
                state["prime_capture"] = False
                return
            state["phase"] = "export"
            return
        if state["phase"] == "export":
            if state["file"]:
                unreal.RenderingLibrary.export_render_target(world, target, captures.as_posix(), state["file"])
                if not (captures / state["file"]).is_file():
                    raise RuntimeError("UE did not export " + state["file"])
                state["count"] += 1
            state["phase"] = "seek"
            return
        job = next(jobs, None)
        if job is None:
            unreal.log(f"AILipSync QA: rendered {state['count']} independent review frames.")
            if video_mode:
                if state["count"] != len(variants) * sum(clip["count"] for clip in video_clips):
                    raise RuntimeError("Incomplete closure video capture.")
                (captures / "manifest.json").write_text(json.dumps(
                    {"fps": 30, "stride": 2, "variants": variants, "clips": video_clips},
                    ensure_ascii=False, indent=2), encoding="utf-8")
            finish()
            return
        sample, variant, frame, fps, save = job
        switching = (sample, variant) != state["sample"]
        if switching:
            sequence = find_sequence(sample, variant)
            if not sequencer.open_level_sequence(sequence):
                raise RuntimeError("Could not open the Taro sequence for " + sample)
            sequencer.pause()
            sequencer.set_lock_camera_cut_to_viewport(True)
            state["sample"] = sample, variant
        seek = unreal.MovieSceneSequencePlaybackParams()
        seek.set_editor_property("time", frame / fps)
        seek.set_editor_property("position_type", unreal.MovieScenePositionType.TIME)
        seek.set_editor_property("update_method", unreal.UpdatePositionMethod.JUMP)
        sequencer.set_local_position(seek)
        state["file"] = f"{sample}_{variant}_{frame:05}.png" if variant else f"{sample}_{frame:05}.png"
        if not save:
            state["file"] = None
        state["phase"] = "capture"
        state["prime_capture"] = switching
        state["wait"] = 4 if switching else (3 if closure_mode and not video_mode else 1)
        state["settle_until"] = time.monotonic() + (1.5 if closure_mode else 0.6) if switching else 0
    except Exception as exc:
        unreal.log_error(f"AILipSync QA: {exc}")
        finish()


unreal.EditorPythonScripting.set_keep_python_script_alive(True)
state["handler"] = unreal.register_slate_post_tick_callback(tick)

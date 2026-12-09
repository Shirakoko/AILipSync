"""Render the Taro/Ada bakes from AILipSync.Integration.CrossCharacter on the demo stage."""

import hashlib
import json
import os
import time
import traceback
from pathlib import Path

import unreal


def capture_comparison():
    work = Path(os.environ["AILIPSYNC_CROSS_CHARACTER_WORK"])
    smoke = os.environ.get("AILIPSYNC_CROSS_CHARACTER_SMOKE") == "1"
    curves_bytes = (work / "curves.json").read_bytes()
    curve_md5, *paths = (work / "bakes.txt").read_text(encoding="utf-8").splitlines()
    if hashlib.md5(curves_bytes).hexdigest() != curve_md5.lower() or len(paths) != 2:
        raise ValueError("The bake receipt does not match the source curves.")
    source = json.loads(curves_bytes)
    source_fps = source["fps"]
    if source_fps != 60:
        raise ValueError("This comparison expects a 60 fps Claire clip.")
    count = len(source["frames"]) // 2
    jaw = source["channels"].index("jawOpen")
    open_frame = max(range(0, count * 2, 2), key=lambda i: source["frames"][i][jaw])
    closed_frame = min(range(0, count * 2, 2), key=lambda i: source["frames"][i][jaw])
    jobs = iter(sorted({closed_frame, open_frame}) if smoke else range(0, count * 2, 2))
    output = work / ("smoke_frames" if smoke else "frames")
    output.mkdir()

    names = ("taro", "ada")
    editor = unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem)
    world = editor.get_editor_world()
    # This process is dedicated to frame-accurate capture, not gameplay. The
    # hair stays in its authored pose instead of advancing on Slate wall time.
    unreal.SystemLibrary.execute_console_command(world, "r.HairStrands.Simulation 0")
    actors = unreal.get_editor_subsystem(unreal.EditorActorSubsystem)
    stage = actors.get_all_level_actors()
    taro = next(actor for actor in stage if actor.actor_has_tag("AILipSyncDemoCharacter")
                or actor.get_class().get_name() == "BP_Taro_C")
    camera = next(actor for actor in stage if actor.actor_has_tag("AILipSyncDemoCamera"))
    lights = [actor for actor in stage if isinstance(actor, unreal.RectLight)]
    if not lights:
        raise RuntimeError("The demo stage has no rect lights to match for Ada.")
    # Separate dark hair from the background without lighting one subject differently.
    rim = min(lights, key=lambda actor: actor.get_actor_location().y)
    rim_component = rim.get_component_by_class(unreal.RectLightComponent)
    rim_component.set_intensity(rim_component.get_editor_property("intensity") * 2.5)
    stage_offset = unreal.Vector(4000, 0, 0)
    for light in lights:
        if not actors.duplicate_actor(light, world, stage_offset):
            raise RuntimeError("Could not duplicate the matched stage lighting.")
    animations = []
    for path in paths:
        animation = unreal.load_asset(path)
        if (not animation or unreal.EditorAssetLibrary.get_metadata_tag(
                animation, "AILipSync.CurveMD5").lower() != curve_md5.lower()):
            raise RuntimeError("Missing or mismatched bake: " + path)
        animations.append(animation)

    def spawn_mesh(path):
        mesh = unreal.load_asset(path)
        if not mesh:
            raise RuntimeError("Could not load " + path)
        actor = actors.spawn_actor_from_class(unreal.SkeletalMeshActor, taro.get_actor_location() + stage_offset,
                                              taro.get_actor_rotation())
        component = actor.get_component_by_class(unreal.SkeletalMeshComponent)
        component.set_skeletal_mesh_asset(mesh)
        return actor, component

    ada_blueprint = "/Game/MetaHumans/Ada/BP_Ada"
    use_blueprint = unreal.EditorAssetLibrary.does_asset_exist(ada_blueprint)
    if use_blueprint:
        ada_class = unreal.EditorAssetLibrary.load_blueprint_class(ada_blueprint)
        # A level actor is required for Sequencer's actor locator to resolve the component binding.
        # This capture session never saves the level.
        actors.spawn_actor_from_class(ada_class, taro.get_actor_location() + stage_offset, taro.get_actor_rotation())
        ada_actors = []
    else:
        ada, ada_face = spawn_mesh("/Game/MetaHumans/Ada/Face/Ada_FaceMesh")
        ada_body, _ = spawn_mesh("/Game/MetaHumans/Ada/Female/Medium/NormalWeight/Body/f_med_nrw_body")
        ada_shirt, _ = spawn_mesh("/Game/MetaHumans/Common/Female/Medium/NormalWeight/Tops/Shirt/f_med_nrw_top_shirt_nrm")
        ada_actors = [ada, ada_body, ada_shirt]

    def configure_face(face):
        face.set_leader_pose_component(None, True)
        face.set_component_tick_enabled(True)
        face.set_update_animation_in_editor(True)
        face.set_editor_property("visibility_based_anim_tick_option",
                                 unreal.VisibilityBasedAnimTickOption.ALWAYS_TICK_POSE_AND_REFRESH_BONES,
                                 unreal.PropertyAccessChangeNotifyMode.NEVER)
        face.set_editor_property("enable_update_rate_optimizations", False,
                                 unreal.PropertyAccessChangeNotifyMode.NEVER)
        if not face.does_socket_exist("head") or not face.does_socket_exist("FACIAL_C_Jaw"):
            raise RuntimeError("Cannot verify post-process head and jaw motion on " + face.get_path_name())
        unreal.log(f"Cross-character face: {face.get_path_name()}, tick={face.is_component_tick_enabled()}, "
                   f"post-process={face.get_post_process_instance()}, animation={face.get_anim_instance()}")

    def blueprint_face(actor, target_name):
        components = actor.get_components_by_class(unreal.SkeletalMeshComponent)
        for component in components:
            mesh = component.get_skeletal_mesh_asset()
            if mesh and mesh.get_name() == target_name and not component.get_name().startswith("TRASH_"):
                return component
        raise RuntimeError(f"{actor.get_path_name()} has no live {target_name} component; "
                           f"components: {[component.get_name() for component in components]}")

    def stabilize_grooms(subject, force_strands=False, suppress_hair_shadow=False):
        for groom in subject.get_components_by_class(unreal.GroomComponent):
            asset = groom.get_editor_property("groom_asset")
            if not asset:
                continue
            binding = groom.get_editor_property("binding_asset")
            # Take frame-accurate shots with the authored hair in its rest pose, not
            # a simulation advanced by however long each editor frame takes.
            # Rebuild after staging so the render resources see the final transform.
            groom.set_groom_asset(None)
            if force_strands and groom.get_name() == "Hair":
                groom.set_editor_property("use_cards", False, unreal.PropertyAccessChangeNotifyMode.NEVER)
            groom.set_groom_asset(asset)
            # Keep strands and highlights; don't project a jittering strand
            # shadow onto the face in this stepped, non-temporal capture.
            if suppress_hair_shadow and groom.get_name() == "Hair":
                groom.set_cast_shadow(False)
            if groom.get_editor_property("binding_asset") != binding:
                raise RuntimeError("A groom's authored binding changed during capture setup.")
            unreal.log(f"Cross-character static groom: {subject.get_name()}/{groom.get_name()} -> {asset.get_name()}")

    rig = []
    for offset in (unreal.Vector(0, 0, 0), stage_offset):
        target = unreal.RenderingLibrary.create_render_target2d(world, 768, 672, unreal.TextureRenderTargetFormat.RTF_RGBA8)
        actor = actors.spawn_actor_from_class(unreal.SceneCapture2D, camera.get_actor_location() + offset,
                                              camera.get_actor_rotation(), transient=True)
        capture = actor.get_editor_property("capture_component2d")
        capture.set_editor_property("texture_target", target)
        capture.set_editor_property("fov_angle", 19.0)
        capture.set_editor_property("capture_source", unreal.SceneCaptureSource.SCS_FINAL_COLOR_LDR)
        capture.set_editor_property("capture_every_frame", False)
        capture.set_editor_property("capture_on_movement", False)
        rig.append((capture, target))

    state = {"phase": "warm", "settle_until": time.monotonic() + 10, "deadline": time.monotonic() + 260,
             "frames": [], "jaws": {}, "wait": 0}
    sequencer = unreal.LevelSequenceEditorBlueprintLibrary

    def stop(error=None):
        unreal.unregister_slate_post_tick_callback(state["callback"])
        if "sequence" in state:
            sequencer.close_level_sequence()
        if error:
            unreal.log_error(f"Cross-character capture: {error}")
        unreal.SystemLibrary.execute_console_command(world, "QUIT_EDITOR")

    def seek_frame(frame):
        seek = unreal.MovieSceneSequencePlaybackParams()
        seek.set_editor_property("time", frame / source_fps)
        seek.set_editor_property("position_type", unreal.MovieScenePositionType.TIME)
        seek.set_editor_property("update_method", unreal.UpdatePositionMethod.JUMP)
        sequencer.set_local_position(seek)

    def tick(_delta):
        try:
            if time.monotonic() > state["deadline"]:
                raise TimeoutError("capture timed out")
            if time.monotonic() < state["settle_until"]:
                return
            if state["wait"]:
                state["wait"] -= 1
                return
            if state["phase"] == "warm":
                # The Blueprint compiler can replace the initial Face subobject during shader/asset loading.
                if use_blueprint:
                    world_actors = unreal.GameplayStatics.get_all_actors_of_class(world, unreal.Actor)
                    ada_stage = [actor for actor in world_actors if actor.get_class().get_name() == "BP_Ada_C"]
                    if len(ada_stage) != 1:
                        raise RuntimeError(f"Expected a single live Ada actor, got {len(ada_stage)}; "
                                           f"classes: {[actor.get_class().get_name() for actor in world_actors]}")
                else:
                    ada_stage = ada_actors
                # The ordinary editor viewport stays on the Taro stage. Keep both
                # capture subjects at hero LOD so the other stage doesn't lose
                # its groom or its RigLogic post-process to editor LOD selection.
                for subject in (taro, *ada_stage):
                    for lod in subject.get_components_by_class(unreal.LODSyncComponent):
                        lod.set_editor_property("forced_lod", 0, unreal.PropertyAccessChangeNotifyMode.NEVER)
                    for mesh in subject.get_components_by_class(unreal.SkeletalMeshComponent):
                        mesh.set_forced_lod(1)  # Skinned meshes use a one-based forced LOD.
                    for groom in subject.get_components_by_class(unreal.GroomComponent):
                        asset = groom.get_editor_property("groom_asset")
                        if asset:
                            groom.set_visibility(True, True)
                            unreal.log(f"Cross-character groom: {groom.get_path_name()} -> {asset.get_name()}")
                faces = (blueprint_face(taro, "Taro_FaceMesh"),
                         blueprint_face(ada_stage[0], "Ada_FaceMesh") if use_blueprint else ada_face)
                for face in faces:
                    configure_face(face)
                state.update(phase="position", faces=faces, ada_stage=ada_stage, wait=6)
            elif state["phase"] == "position":
                # Match the resting head position only. Animation and DNA stay on their own mesh.
                taro_face, ada_stage_face = state["faces"]
                offset = (taro_face.get_socket_location("head") - ada_stage_face.get_socket_location("head")
                          + stage_offset)
                for actor in state["ada_stage"]:
                    actor.set_actor_location(actor.get_actor_location() + offset, False, False)
                if use_blueprint:
                    ada_grooms = state["ada_stage"][0].get_components_by_class(unreal.GroomComponent)
                    if not any(g.get_name() == "Hair" and g.get_editor_property("groom_asset")
                               and g.get_editor_property("binding_asset") for g in ada_grooms):
                        raise RuntimeError("The full Ada shot needs its original groom and binding.")
                stabilize_grooms(taro, suppress_hair_shadow=True)
                for subject in state["ada_stage"]:
                    stabilize_grooms(subject, force_strands=use_blueprint)
                asset_tools = unreal.AssetToolsHelpers.get_asset_tools()
                package, name = asset_tools.create_unique_asset_name(
                    "/Game/AILipSync/Generated/CrossCharacter/LS_CrossCharacterCapture", "")
                sequence = asset_tools.create_asset(name, package.rsplit("/", 1)[0],
                                                    unreal.LevelSequence, unreal.LevelSequenceFactoryNew())
                sequence.set_display_rate(unreal.FrameRate(source_fps, 1))
                sequence.set_playback_start(0)
                sequence.set_playback_end(len(source["frames"]))
                binding_ids = []
                for face, animation in zip(state["faces"], animations, strict=True):
                    binding = sequence.add_possessable(face)
                    binding_ids.append(sequence.get_binding_id(binding))
                    track = binding.add_track(unreal.MovieSceneSkeletalAnimationTrack)
                    section = track.add_section()
                    params = section.get_editor_property("params")
                    params.set_editor_property("animation", animation)
                    params.set_editor_property("force_custom_mode", True)
                    section.set_editor_property("params", params)
                    section.set_range(0, len(source["frames"]))
                if not sequencer.open_level_sequence(sequence):
                    raise RuntimeError("Could not open the synchronized capture sequence.")
                sequencer.pause()
                seek_frame(0)
                state.update(phase="preroll", sequence=sequence, binding_ids=binding_ids, wait=6, preroll=12)
            elif state["phase"] == "preroll":
                # Rebuilding the groom can leave its render resources unpopulated on
                # the initial view. Submit offscreen work before recording frame zero.
                for capture, _ in rig:
                    capture.capture_scene()
                state["preroll"] -= 1
                if not state["preroll"]:
                    state.update(phase="seek", wait=2)
            elif state["phase"] == "seek":
                if not state["frames"]:
                    for face, binding_id in zip(state["faces"], state["binding_ids"], strict=True):
                        bound = sequencer.get_bound_objects(binding_id)
                        if face not in bound:
                            raise RuntimeError(f"Sequencer did not bind {face.get_path_name()}: {bound}")
                frame = next(jobs, None)
                if frame is None:
                    jaw_motion = {}
                    for name_index, name in enumerate(names):
                        a, b = (state["jaws"][i][name_index] for i in (closed_frame, open_frame))
                        distance = (a[0] - b[0]).length()
                        angle = max(abs((getattr(a[1], key) - getattr(b[1], key) + 180) % 360 - 180)
                                    for key in ("pitch", "yaw", "roll"))
                        jaw_motion[name] = {"distance_cm": distance, "max_rotation_delta_deg": angle}
                        if distance < 0.05 and angle < 0.5:
                            raise RuntimeError("No evaluated jaw motion on " + name)
                    (output / "manifest.json").write_text(json.dumps({
                        "source_fps": source_fps, "video_fps": 30, "names": names,
                        "curve_md5": curve_md5, "frames": state["frames"],
                        "comparison_frames": [closed_frame, open_frame],
                        "jaw_motion": jaw_motion,
                        "animation_paths": paths,
                    }, indent=2), encoding="utf-8")
                    unreal.log(f"Cross-character capture: {len(state['frames'])} matched frames; jaw travel {jaw_motion}")
                    stop()
                    return
                seek_frame(frame)
                state.update(phase="render", wait=3 if not state["frames"] else 1, frame=frame)
            elif state["phase"] == "render":
                for capture, _ in rig:
                    capture.capture_scene()
                state["phase"] = "export"
            elif state["phase"] == "export":
                frame = state["frame"]
                if frame in (open_frame, closed_frame):
                    state["jaws"][frame] = [(face.get_socket_location("FACIAL_C_Jaw") -
                                             face.get_socket_location("head"),
                                             face.get_socket_rotation("FACIAL_C_Jaw")) for face in state["faces"]]
                    for face in state["faces"]:
                        instance = face.get_anim_instance()
                        curve = instance.get_curve_value("CTRL_expressions_jawOpen") if instance else None
                        unreal.log(f"Cross-character pose: frame={frame} {face.get_path_name()}, jaw curve={curve}")
                for name, (_, target) in zip(names, rig, strict=True):
                    filename = f"{name}_{frame:05}.png"
                    unreal.RenderingLibrary.export_render_target(world, target, output.as_posix(), filename)
                    if not (output / filename).is_file():
                        raise RuntimeError("Missing render " + filename)
                state["frames"].append(frame)
                state["phase"] = "seek"
        except Exception:
            stop(f"{state['phase']}: {traceback.format_exc()}")

    unreal.EditorPythonScripting.set_keep_python_script_alive(True)
    state["callback"] = unreal.register_slate_post_tick_callback(tick)


try:
    capture_comparison()
except Exception:
    world = unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).get_editor_world()
    unreal.SystemLibrary.execute_console_command(world, "QUIT_EDITOR")
    raise

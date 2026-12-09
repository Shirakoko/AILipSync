"""Run with the UE 5.5 Python commandlet on the Epic MetaHumans sample project."""

import argparse
import json
from pathlib import Path

import unreal


CHARACTER = "/Game/MetaHumans/Taro/BP_Taro"
FACE_POSE = "/Game/MetaHumans/Common/Common/Mocap/mh_arkit_mapping_pose"
ROOTS = (CHARACTER, FACE_POSE)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dest", type=Path, required=True)
    parser.add_argument("--apply", action="store_true")
    parser.add_argument("--legacy", action="store_true", help="Use UE's same-mount package migration path.")
    args = parser.parse_args()

    source = Path(unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_dir())).resolve()
    dest = args.dest.resolve(strict=True)
    destination = dest / "Content"
    if source == dest or not (dest / "AILipSync.uproject").is_file() or not destination.is_dir():
        raise RuntimeError("Destination must be a separate AILipSync project with a Content folder.")

    source_project = source / "MetaHuman.uproject"
    if json.loads(source_project.read_text(encoding="utf-8-sig"))["EngineAssociation"] != "5.5":
        raise RuntimeError("Use the official MetaHuman project saved for UE 5.5.")
    if not unreal.SystemLibrary.get_engine_version().startswith("5.5."):
        raise RuntimeError("Run this migration from Unreal Engine 5.5.")

    registry = unreal.AssetRegistryHelpers.get_asset_registry()
    registry.search_all_assets(True)
    options = unreal.AssetRegistryDependencyOptions()
    options.set_editor_property("include_hard_package_references", True)
    options.set_editor_property("include_soft_package_references", True)

    packages = set()
    pending = list(ROOTS)
    while pending:
        name = pending.pop()
        if name in packages or not name.startswith("/Game/"):
            continue
        if not registry.get_assets_by_package_name(name):
            raise RuntimeError(f"Project dependency cannot be located: {name}")
        packages.add(name)
        pending.extend(str(dep) for dep in registry.get_dependencies(name, options) or [])

    existing = []
    for name in packages:
        relative = name[len("/Game/"):]
        for extension in (".uasset", ".umap", ".uexp", ".ubulk"):
            target = (destination / (relative + extension)).resolve()
            if not target.is_relative_to(destination):
                raise RuntimeError(f"Content path goes outside the destination: {target}")
            if target.exists():
                existing.append(str(target))
    unreal.log(f"AILipSync migration plan: {len(packages)} project packages; roots={ROOTS}; destination={destination}")
    if existing:
        raise RuntimeError(f"{len(existing)} destination paths already exist; refusing to replace assets: {existing[:4]}")

    if args.apply:
        if args.legacy:
            unreal.SystemLibrary.execute_console_command(None, "AssetTools.UseNewPackageMigration 0")
        migration = unreal.MigrationOptions()
        migration.set_editor_property("asset_conflict", unreal.AssetMigrationConflict.CANCEL)
        unreal.AssetToolsHelpers.get_asset_tools().migrate_packages(list(ROOTS), destination.as_posix() + "/", migration)
        for name in ROOTS:
            if not (destination / (name[len("/Game/"):] + ".uasset")).is_file():
                raise RuntimeError(f"Unreal migration did not save {name}. See migration log.")
        unreal.log("AILipSync migration completed: Taro and the ARKit Pose Asset arrived in Content.")


if __name__ == "__main__":
    main()

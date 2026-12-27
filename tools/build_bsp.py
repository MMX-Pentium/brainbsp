#!/usr/bin/env python3
"""
MIT License — SHARP Brain CE 6.0 BSP (BRAINMX28)

Automated CLI builder for BrainBringup / BrainDesktop on Windows CE 6.0.
Parses the .pbxml directly to avoid the AnyCPU pbxmlutils.exe WOW6432Node issue
on 64-bit Windows, configures wince.bat, invokes `blddemo clean -q` (never bare
blddemo without -q/-qbsp), validates NK.bin via check_nkbin.py, and emits SD
artifacts + manifest outside src/.
"""

from __future__ import annotations

import argparse
import datetime
import shutil
import subprocess
import sys
import xml.etree.ElementTree as ET
from pathlib import Path
from typing import Dict, List, Tuple

PB_NS = {"pb": "urn:PBCommon-schema"}
CAT_NS = {"cat": "urn:Microsoft.PlatformBuilder/Catalog"}


def load_bsp_catalog_vars(wince_root: Path, bsp_folder: str) -> Dict[str, List[str]]:
    """Map BSP catalog item IDs (from PLATFORM/<bsp>/CATALOG/*.pbcxml) to their Variable names."""
    mapping: Dict[str, List[str]] = {}
    cat_dir = wince_root / "PLATFORM" / bsp_folder / "CATALOG"
    if not cat_dir.exists():
        return mapping
    for pbc in sorted(cat_dir.glob("*.pbcxml")):
        try:
            tree = ET.parse(pbc)
        except ET.ParseError:
            continue
        for item in tree.getroot().findall(".//cat:Item", CAT_NS):
            cid = item.attrib.get("Id", "")
            if not cid:
                continue
            vars_list = [
                v.text.strip()
                for v in item.findall("cat:Variable", CAT_NS)
                if v.text and v.text.strip()
            ]
            if vars_list:
                mapping[cid] = vars_list
    return mapping


def parse_pbxml(pbxml_path: Path, build_type: str, wince_root: Path) -> Dict[str, object]:
    tree = ET.parse(pbxml_path)
    root = tree.getroot()
    platform_name = root.attrib["PlatformName"]

    anchored: List[str] = []
    extra_img_vars: Dict[str, str] = {}
    for feat in root.findall("pb:FeatureCollection[@Name='AnchoredFeatures']/pb:Feature", PB_NS):
        cid = feat.attrib.get("CatalogItemId", "")
        if cid.lower().startswith("item:ms:sysgen_"):
            var_name = cid.split(":")[-1].upper()
            # Catalog Item:MS:sysgen_sdbus2 sets SYSGEN_SDBUS=1 + IMGSDBUS2=1
            if var_name == "SYSGEN_SDBUS2":
                anchored.append("SYSGEN_SDBUS")
                extra_img_vars["IMGSDBUS2"] = "1"
            else:
                anchored.append(var_name)

    target_cfg = None
    for cfg in root.findall("pb:ConfigurationCollection/pb:Configuration", PB_NS):
        if cfg.attrib.get("BuildType", "").lower() == build_type.lower():
            target_cfg = cfg
            break
    if target_cfg is None:
        raise RuntimeError(f"No configuration with BuildType={build_type} in {pbxml_path}")

    bsp_el = target_cfg.find("pb:BoardSupportPackage", PB_NS)
    cpu_el = target_cfg.find("pb:Cpu", PB_NS)
    bsp_folder = bsp_el.attrib["PlatformFolder"] if bsp_el is not None else "BRAINMX28"
    cpu_name = cpu_el.attrib["CpuName"] if cpu_el is not None else "ARMV4I"

    build_opts: Dict[str, bool] = {}
    for opt in target_cfg.findall("pb:BuildOptionCollection/pb:BuildOption", PB_NS):
        name = opt.attrib.get("OptionName", "")
        val = opt.attrib.get("OptionValue", "").lower() == "true"
        if name:
            build_opts[name] = val

    env_vars: Dict[str, str] = dict(extra_img_vars)

    # Expand BSP Catalog items selected in BspFeatures (matches VS2005 PBXmlUtils behavior)
    bsp_cat_vars = load_bsp_catalog_vars(wince_root, bsp_folder)
    for feat in target_cfg.findall("pb:FeatureCollection[@Name='BspFeatures']/pb:Feature", PB_NS):
        cid = feat.attrib.get("CatalogItemId", "")
        if cid in bsp_cat_vars:
            for var_name in bsp_cat_vars[cid]:
                env_vars[var_name] = "1"

    env_dict = target_cfg.find("pb:StringDictionary[@Name='EnvironmentVariables']", PB_NS)
    if env_dict is not None:
        for item in env_dict:
            k = item.attrib.get("Key") or item.attrib.get("Name")
            if item.text is not None:
                v = item.text.strip()
            else:
                v = item.attrib.get("Value", "")
            if k:
                env_vars[k] = v

    locale_el = target_cfg.find("pb:LocaleInfo", PB_NS)
    default_lcid = int(locale_el.attrib.get("DefaultLocale", "1033")) if locale_el is not None else 1033
    locale_hex = f"{default_lcid:04X}"
    localize_build = (
        locale_el.attrib.get("LocalizeTheBuild", "True").lower() == "true"
        if locale_el is not None
        else True
    )

    return {
        "platform_name": platform_name,
        "bsp_folder": bsp_folder,
        "cpu": cpu_name,
        "sysgen_vars": sorted(set(anchored)),
        "build_opts": build_opts,
        "env_vars": env_vars,
        "locale_hex": locale_hex,
        "localize_build": localize_build,
    }


def prepare_project_tree(
    design_dir: Path,
    project_root: Path,
    flat_release_dir: Path,
    project_name: str,
) -> None:
    oak_files_dst = project_root / "OAK" / "FILES"
    oak_misc_dst = project_root / "OAK" / "MISC"
    oak_files_dst.mkdir(parents=True, exist_ok=True)
    oak_misc_dst.mkdir(parents=True, exist_ok=True)
    flat_release_dir.mkdir(parents=True, exist_ok=True)

    src_oak_files = design_dir / "OAK" / "FILES"
    for fname in ("project.bib", "project.reg", "project.dat", "project.db"):
        src_f = src_oak_files / fname
        dst_f = oak_files_dst / fname
        if src_f.exists():
            shutil.copy2(src_f, dst_f)
        elif not dst_f.exists():
            dst_f.write_text("", encoding="ascii")

    # Minimal project cesysgen.bat (delegates to CEBASE sysgen) & user sysgen bat
    cesysgen_bat = oak_misc_dst / "cesysgen.bat"
    cesysgen_bat.write_text(
        "@echo off\r\n"
        "call %_PUBLICROOT%\\cebase\\oak\\misc\\cesysgen.bat %*\r\n"
        "goto :EOF\r\n",
        encoding="ascii",
    )

    proj_bat = oak_misc_dst / f"{project_name}.bat"
    proj_bat.write_text(
        "@echo off\r\n"
        "if /i \"%1\"==\"preproc\" goto :EOF\r\n"
        "if /i \"%1\"==\"pass1\" goto :EOF\r\n"
        "if /i \"%1\"==\"pass2\" goto :EOF\r\n"
        "if /i \"%1\"==\"report\" goto :EOF\r\n",
        encoding="ascii",
    )


def write_build_script(
    script_path: Path,
    wince_root: Path,
    project_root: Path,
    flat_release_dir: Path,
    cfg: Dict[str, object],
    build_type: str,
    blddemo_args: str,
) -> None:
    wincedebug = "debug" if build_type.lower() == "debug" else "retail"
    project_name = str(cfg["platform_name"])
    bsp_folder = str(cfg["bsp_folder"])
    cpu = str(cfg["cpu"])
    locale_hex = str(cfg["locale_hex"])

    lines: List[str] = [
        "@echo off",
        f"set _WINCEROOT={wince_root}",
        f"set _PROJECTROOT={project_root}",
        f"set _FLATRELEASEDIR={flat_release_dir}",
        f"set LOCALE={locale_hex}",
        # Set USING_PB_WORKSPACE_ENVIRONMENT=1 for wince.bat, but leave PBWORKSPACE unset
        # so blddemo skips AnyCPU pbxmlutils.exe on 64-bit Windows.
        "set USING_PB_WORKSPACE_ENVIRONMENT=1",
        "set PBWORKSPACE=",
        f"call {wince_root}\\PUBLIC\\COMMON\\OAK\\MISC\\wince.bat {cpu} {project_name} {bsp_folder}",
        f"set _PROJECTROOT={project_root}",
        f"set _PROJECTOAKROOT={project_root}\\OAK",
        f"set _FLATRELEASEDIR={flat_release_dir}",
        f"set WINCEDEBUG={wincedebug}",
        "set IMGNODEBUGGER=",
        "set IMGNOKITL=",
        "set IMGEBOOT=",
        "set IMGFLASH=",
        "set IMGPROFILER=",
        "set IMGCELOGENABLE=",
        "set IMGAUTOFLUSH=",
        "set IMGOSCAPTURE=",
        "set WINCESHIP=",
        "set IMGRAM64=",
        "set IMGHDSTUB=",
        "set BUILD_MULTIPROCESSOR=1",
        f"set _USER_SYSGEN_BAT_FILES={project_root}\\OAK\\MISC\\{project_name}.bat",
        f"set IMGNOLOC={'0' if cfg['localize_build'] else '1'}",
        "set IMGSTRICTLOC=0",
    ]

    for sg in cfg["sysgen_vars"]:  # type: ignore[union-attr]
        lines.append(f"set {sg}=1")

    for opt_name, enabled in cfg["build_opts"].items():  # type: ignore[union-attr]
        lines.append(f"set {opt_name}={'1' if enabled else ''}")

    for k, v in cfg["env_vars"].items():  # type: ignore[union-attr]
        lines.append(f"set {k}={v}")

    lines.append(f"echo === Running: blddemo {blddemo_args} ===")
    lines.append(f"call blddemo {blddemo_args}")
    lines.append("exit /b %ERRORLEVEL%")

    script_path.write_text("\r\n".join(lines) + "\r\n", encoding="ascii")


def main() -> int:
    parser = argparse.ArgumentParser(description="Clean CLI builder for BRAINMX28 CE 6.0 images.")
    parser.add_argument(
        "--design",
        default="BrainBringup",
        help="OSDesign name under WINCE600\\OSDesigns (default: BrainBringup)",
    )
    parser.add_argument(
        "--config",
        default="Retail",
        choices=["Retail", "Debug"],
        help="BuildType in .pbxml (default: Retail)",
    )
    parser.add_argument(
        "--wince-root",
        default=r"C:\WINCE600",
        help="Path to WINCE600 root (default: C:\\WINCE600)",
    )
    parser.add_argument(
        "--out-root",
        default=r"C:\dev\brainbsp\out",
        help="Non-public output root for SD artifacts (default: C:\\dev\\brainbsp\\out)",
    )
    parser.add_argument(
        "--quick-bsp",
        action="store_true",
        help="Run 'blddemo -qbsp' (fast BSP-only rebuild) instead of 'blddemo clean -q'",
    )
    parser.add_argument(
        "--skip-deploy",
        action="store_true",
        help="Skip running deploy_bsp.py before building",
    )
    args = parser.parse_args()

    tools_dir = Path(__file__).resolve().parent
    wince_root = Path(args.wince_root)

    # Step 1: Deploy MIT overlay onto local EVK allowlist
    if not args.skip_deploy:
        deploy_cmd = [
            sys.executable,
            str(tools_dir / "deploy_bsp.py"),
            "--wince-root",
            str(wince_root),
        ]
        if args.quick_bsp:
            deploy_cmd.append("--preserve-build")
        res = subprocess.run(deploy_cmd, check=False)
        if res.returncode != 0:
            return res.returncode

    design_dir = wince_root / "OSDesigns" / args.design
    pbxml_path = design_dir / f"{args.design}.pbxml"
    if not pbxml_path.exists():
        raise RuntimeError(f"OSDesign .pbxml not found: {pbxml_path}")

    cfg = parse_pbxml(pbxml_path, args.config, wince_root)
    bsp_folder = str(cfg["bsp_folder"])
    cpu = str(cfg["cpu"])
    rel_suffix = "Debug" if args.config == "Debug" else "Release"

    project_root = design_dir / "Wince600" / f"{bsp_folder}_{cpu}"
    flat_release_dir = design_dir / "RelDir" / f"{bsp_folder}_{cpu}_{rel_suffix}"
    prepare_project_tree(design_dir, project_root, flat_release_dir, str(cfg["platform_name"]))

    # Enforce safe blddemo flags (NEVER bare blddemo without -q / -qbsp!)
    blddemo_args = "-qbsp" if args.quick_bsp else "clean -q"
    bat_path = project_root / "RunBrainBuild.bat"
    write_build_script(
        bat_path, wince_root, project_root, flat_release_dir, cfg, args.config, blddemo_args
    )

    build_log_dir = Path(args.out_root) / args.design / "logs"
    build_log_dir.mkdir(parents=True, exist_ok=True)
    cmd_log = build_log_dir / "cli_build.log"

    print(f"Starting CE 6.0 build ({args.design} / {args.config} / blddemo {blddemo_args})...")
    with cmd_log.open("w", encoding="utf-8", errors="replace") as lf:
        proc = subprocess.run(
            ["cmd.exe", "/c", str(bat_path)],
            stdout=lf,
            stderr=subprocess.STDOUT,
            check=False,
        )

    build_err = wince_root / "build.err"
    nk_bin = flat_release_dir / "nk.bin"

    # Copy WINCE600 build logs into non-public out/logs for inspection (prune stale logs first)
    for log_name in ("build.log", "build.wrn", "build.err"):
        dst_log = build_log_dir / log_name
        if dst_log.exists():
            dst_log.unlink()
        p = wince_root / log_name
        if p.exists():
            shutil.copy2(p, dst_log)
    for mi_name in ("makeimg.out", "SysgenSettings.out"):
        dst_mi = build_log_dir / mi_name
        if dst_mi.exists():
            dst_mi.unlink()
        p = flat_release_dir / mi_name
        if p.exists():
            shutil.copy2(p, dst_mi)

    if proc.returncode != 0 or build_err.exists() or not nk_bin.exists():
        print(f"BUILD FAILED (rc={proc.returncode}). Inspect logs in {build_log_dir}")
        if build_err.exists():
            print("--- build.err ---")
            print(build_err.read_text(encoding="utf-8", errors="replace")[:4000])
        return 1

    # Step 3: Validate NK.bin and emit SD artifacts (direct 0x80200000 + shifted 0xA0200000)
    build_id = datetime.datetime.now().strftime(f"{args.design}-%Y%m%d-%H%M%S")
    sd_dir = Path(args.out_root) / args.design / "sd"
    sd_a0_dir = Path(args.out_root) / args.design / "sd_a0"

    check_direct = subprocess.run(
        [
            sys.executable,
            str(tools_dir / "check_nkbin.py"),
            str(nk_bin),
            "--out",
            str(sd_dir / "EDSA1EXE.BIN"),
            "--manifest",
            str(sd_dir / "manifest.json"),
            "--build-id",
            build_id,
        ],
        check=False,
    )
    if check_direct.returncode != 0:
        return check_direct.returncode

    check_a0 = subprocess.run(
        [
            sys.executable,
            str(tools_dir / "check_nkbin.py"),
            str(nk_bin),
            "--shift-uncached",
            "--out",
            str(sd_a0_dir / "EDSA1EXE.BIN"),
            "--manifest",
            str(sd_a0_dir / "manifest.json"),
            "--build-id",
            f"{build_id}-a0",
        ],
        check=False,
    )
    return check_a0.returncode


if __name__ == "__main__":
    sys.exit(main())

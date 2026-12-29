#!/usr/bin/env python3
"""Run the Tiny Tapeout LibreLane hardening in stages, so each fits in one 6 h GitHub job.

Used by .github/workflows/gds.yaml. Run from the repository root with tt-support-tools checked
out in ./tt (as tt-gds-action does). Each stage runs the same LibreLane command that
`tt_tool.py --harden` runs, with --to / --from added:

  pre   synthesis to the last STA before detailed routing (fresh run directory)
  drt   detailed routing only
  post  everything after detailed routing, then the files `tt_tool.py --harden` writes
        afterwards (final/commit_id.json and pdk.json)
  pack  write runs.tar of runs/wokwi for the next job, dropping large files that the latest
        state no longer references (old ODB/DEF snapshots); they become empty
        placeholders, because LibreLane re-loads every finished step and checks its paths exist
"""
import glob
import json
import os
import subprocess
import sys
import tarfile

PRE_LAST = "OpenROAD.STAMidPNR-3"
DRT = "OpenROAD.DetailedRouting"
POST_FIRST = "OpenROAD.RepairAntennasPostDRT"
RUN = "runs/wokwi"


def project():
    sys.path.insert(0, "tt")
    from project import Project  # tt-support-tools

    pdk = os.environ.get("PDK", "ihp-sg13cmos5l")
    return Project(0, "unknown", ".", pdk, is_user_project=True)


def librelane(p, extra):
    pdk_root = '--pdk-root "$PDK_ROOT"' if "PDK_ROOT" in os.environ else ""
    cmd = (f"python -m librelane {pdk_root} --docker-no-tty --dockerized {pdk_root} "
           f"{p.tech.librelane_pdk_args} --run-tag wokwi --force-run-dir {RUN} "
           f"--hide-progress-bar src/config_merged.json {extra}")
    print(cmd, flush=True)
    if subprocess.run(cmd, shell=True).returncode != 0:
        sys.exit("harden stage failed")


def finish(p):
    from librelane_utils import write_pdk_json

    with open(os.path.join(RUN, "final", "commit_id.json"), "w") as f:
        json.dump({"app": f"Tiny Tapeout {p.get_tt_tools_version()}",
                   "repo": p.get_git_remote(), "commit": p.get_git_commit_hash(),
                   "workflow_url": p.get_workflow_url()}, f, indent=2)
        f.write("\n")
    with open(os.path.join(RUN, "resolved.json")) as f:
        ll_config = json.load(f)
    write_pdk_json(p.tech, ll_config, os.path.join(RUN, "pdk.json"))


def referenced(obj, out):
    if isinstance(obj, dict):
        for v in obj.values():
            referenced(v, out)
    elif isinstance(obj, list):
        for v in obj:
            referenced(v, out)
    elif isinstance(obj, str) and os.path.isabs(obj):
        out.add(os.path.realpath(obj))


def pack():
    states = sorted(glob.glob(os.path.join(RUN, "*", "state_out.json")), key=os.path.getmtime)
    keep = set()
    if states:
        with open(states[-1]) as f:
            referenced(json.load(f), keep)
    dropped = 0

    def flt(ti):
        nonlocal dropped
        if ti.isfile() and ti.size > (1 << 20) and os.path.realpath(ti.name) not in keep:
            dropped += ti.size
            ti.size = 0   # keep an empty placeholder: LibreLane checks that old step outputs exist
        return ti

    with tarfile.open("runs.tar", "w") as t:
        t.add(RUN, filter=flt)
    print(f"runs.tar: {os.path.getsize('runs.tar') >> 20} MiB, dropped {dropped >> 20} MiB "
          f"of unreferenced snapshots", flush=True)


def main():
    stage = sys.argv[1] if len(sys.argv) > 1 else ""
    if stage == "pack":
        return pack()
    p = project()
    if stage == "pre":
        p.create_merged_config()
        subprocess.run(["rm", "-rf", RUN], check=True)
        os.makedirs(RUN)
        librelane(p, f"--to {PRE_LAST}")
    elif stage == "drt":
        librelane(p, f"--only {DRT}")
    elif stage == "post":
        librelane(p, f"--from {POST_FIRST}")
        finish(p)
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()

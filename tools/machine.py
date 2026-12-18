# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0

"""Choose allowed CPUs using the topology the kernel actually exposes."""

import os
import subprocess
import sys
from collections import defaultdict
from pathlib import Path

from walks import SERVICE, cpu_count


def machine():
    if sys.platform == "darwin":

        def sysctl(key):
            return subprocess.check_output(["sysctl", "-n", key], text=True).strip()

        # A performance level describes potential placement. Darwin can
        # move the worker between levels during a measurement.
        return {
            "model": sysctl("machdep.cpu.brand_string"),
            "placement": "uncontrolled",
            "usage_scope": "process",
            "logical_cpus": int(sysctl("hw.logicalcpu")),
            "page_bytes": os.sysconf("SC_PAGE_SIZE"),
            "l2_choices": [
                int(sysctl(f"hw.perflevel{i}.l2cachesize"))
                for i in range(int(sysctl("hw.nperflevels")))
            ],
        }
    cpuinfo = Path("/proc/cpuinfo").read_text().splitlines()
    model = next(
        (s.split(":", 1)[1].strip() for s in cpuinfo if s.startswith("model name")),
        None,
    )
    data = {}
    for cpu in sorted(os.sched_getaffinity(0)):
        root = Path(f"/sys/devices/system/cpu/cpu{cpu}")

        def field(relative, fallback, root=root):
            p = root / relative
            return p.read_text().strip() if p.is_file() else fallback

        caches = {}
        for folder in (root / "cache").glob("index*"):
            if field(folder / "type", "") not in {"Data", "Unified"}:
                continue
            size = field(folder / "size", "0").upper()
            unit = 1024 if size.endswith("K") else 1024**2 if size.endswith("M") else 1
            caches[field(folder / "level", "?")] = {
                "bytes": int(size.rstrip("KM")) * unit,
                "cpus": field(folder / "shared_cpu_list", str(cpu)),
            }
        data[cpu] = {
            "socket": field("topology/physical_package_id", "?"),
            "node": next((p.name[4:] for p in root.glob("node[0-9]*")), "?"),
            "core": field("topology/thread_siblings_list", str(cpu)),
            "cache": caches,
        }
    return {"model": model, "cpus": data}


def order(topology, placement):
    cpus = topology["cpus"]
    if placement == "number":
        return sorted(cpus)
    groups = defaultdict(list)
    for cpu, info in cpus.items():
        llc = info["cache"].get("3", {}).get("cpus", "?")
        groups[(info["socket"], info["node"], llc, info["core"])].append(cpu)
    result = []
    rank = defaultdict(int)
    # Give each core one slot before admitting siblings, except when
    # deliberately placing adjacent workers on a single core.
    for core in sorted(groups, key=lambda x: (x[:3], min(groups[x]))):
        for lane, cpu in enumerate(sorted(groups[core])):
            group = core[:3]
            if placement == "siblings":
                key = group, rank[group], lane
            elif placement == "spread":
                key = lane, rank[group], group
            elif placement == "compact":
                key = lane, group, rank[group]
            else:
                raise ValueError(f"unknown placement {placement}")
            result.append((key, cpu))
        rank[core[:3]] += 1
    return [cpu for _, cpu in sorted(result)]


def choose(topology, cell, pins):
    n = cpu_count(cell)
    if topology.get("placement") == "uncontrolled":
        if (
            cell["job"] in SERVICE
            or (cell["job"] == "slice" and n != 1)
            or cell.get("pmu")
            or pins
            or "placement" in cell
        ):
            raise ValueError(
                "on macOS use unpinned operator workloads, pmu=0 and one worker for slice"
            )
        return []
    pool = pins or order(topology, cell.get("placement", "compact"))
    if (
        n > len(pool)
        or len(set(pool)) != len(pool)
        or not set(pool) <= topology["cpus"].keys()
    ):
        raise ValueError(f"need {n} distinct allowed CPUs, available order is {pool}")
    return pool[:n]


def coordinate(topology, cpus):
    if topology.get("placement") == "uncontrolled":
        if cpus != []:
            raise ValueError("expected an explicit empty CPU list on an unpinned host")
        return {"cpus": "uncontrolled"}
    info = [
        topology["cpus"][str(i)] if str(i) in topology["cpus"] else topology["cpus"][i]
        for i in cpus
    ]

    def capacity(level):
        return sum(
            {
                x["cache"][level]["cpus"]: x["cache"][level]["bytes"]
                for x in info
                if level in x["cache"]
            }.values()
        )

    return {
        "cpus": ",".join(map(str, cpus)),
        "cores": len({x["core"] for x in info}),
        "nodes": len({x["node"] for x in info})
        if all(x["node"] != "?" for x in info)
        else None,
        "llcs": len({x["cache"]["3"]["cpus"] for x in info})
        if all("3" in x["cache"] for x in info)
        else None,
        "l2_bytes": capacity("2") or None,
        "l3_bytes": capacity("3") or None,
    }

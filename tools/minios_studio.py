#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
MiniOS Studio - 专业剖析工作台 (方案 B: 浅/深双模极简研发风)
零侵入、零第三方依赖（仅使用 Python 3.7+ 标准库）的 MiniOS 图形化仿真与自检工具。

放置路径：MiniOS-student/tools/minios_studio.py
启动方式：python3 tools/minios_studio.py  （Windows 下直接双击 tools\\start_gui.bat）
说明：
  - 不修改任何现有 MiniOS C++ 源码，不影响三层防篡改与 SHA-256 校验；
  - 兼容学生框架与教师参考实现两种控制台快照格式；
  - 通过标准输入/输出管道逐周期驱动 minios.exe，精确检测停机；
  - 对 log/ 目录仅作只读解析以绘制历史优化曲线，绝不篡改遥测日志。
"""

import argparse
import glob
import http.server
import json
import os
import platform
import re
import shutil
import socket
import socketserver
import subprocess
import threading
import time
import urllib.parse
import webbrowser

# ==================== 路径与常量配置 ====================

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
if os.path.basename(SCRIPT_DIR).lower() == "tools" and os.path.exists(os.path.join(os.path.dirname(SCRIPT_DIR), "main.cpp")):
    ROOT_DIR = os.path.dirname(SCRIPT_DIR)
elif os.path.exists(os.path.join(SCRIPT_DIR, "main.cpp")):
    ROOT_DIR = SCRIPT_DIR
else:
    ROOT_DIR = os.getcwd()

IS_WIN = (platform.system().lower() == "windows")
EXE_CANDIDATES = [
    os.path.join(ROOT_DIR, "minios.exe"),
    os.path.join(ROOT_DIR, "MiniOS.exe"),
    os.path.join(ROOT_DIR, "minios"),
]
PROBE_EXE_CANDIDATES = [
    os.path.join(ROOT_DIR, "probe", "hw_probe_demo.exe"),
    os.path.join(ROOT_DIR, "hw_probe_demo.exe"),
    os.path.join(ROOT_DIR, "probe", "hw_probe_demo"),
    os.path.join(ROOT_DIR, "hw_probe_demo"),
]

# 公开负载 W4 教材基准锚点（与 tools/accept.py 完全一致）
W4_BASE_T = 624.0
W4_BASE_R = 188.50
W4_BASE_W = 45.33


def find_minios_exe():
    for p in EXE_CANDIDATES:
        if os.path.isfile(p):
            return p
    return EXE_CANDIDATES[0] if IS_WIN else EXE_CANDIDATES[-1]


def find_probe_exe():
    for p in PROBE_EXE_CANDIDATES:
        if os.path.isfile(p):
            return p
    return PROBE_EXE_CANDIDATES[0] if IS_WIN else PROBE_EXE_CANDIDATES[2]

def get_build_status():
    exe = find_minios_exe()
    exists = os.path.isfile(exe)
    exe_mtime = os.path.getmtime(exe) if exists else 0.0
    exe_mtime_str = time.strftime("%H:%M:%S", time.localtime(exe_mtime)) if exists else ""
    src_dirty = False
    if exists:
        for sub in ("common", "kernel", "proc", "mem", "disk", "dev"):
            d = os.path.join(ROOT_DIR, sub)
            if not os.path.isdir(d):
                continue
            for fn in os.listdir(d):
                if fn.endswith((".cpp", ".h")):
                    fp = os.path.join(d, fn)
                    try:
                        if os.path.getmtime(fp) > exe_mtime + 0.5:
                            src_dirty = True
                            break
                    except OSError:
                        pass
            if src_dirty:
                break
    return {
        "exe_path": exe,
        "exe_exists": exists,
        "exe_mtime": exe_mtime,
        "exe_mtime_str": exe_mtime_str,
        "src_dirty": src_dirty,
    }


def decode_bytes(raw):
    if not raw:
        return ""
    # Windows 下 Dev-C++ 编译出的程序默认输出 GBK；Linux 下部分文件也可能含 GBK 字面量
    encodings = ("gbk", "utf-8") if IS_WIN else ("utf-8", "gbk")
    for enc in encodings:
        try:
            return raw.decode(enc)
        except UnicodeDecodeError:
            continue
    return raw.decode("gbk", errors="replace") if IS_WIN else raw.decode("utf-8", errors="replace")


def read_text_file(path):
    if not os.path.isfile(path):
        return ""
    with open(path, "rb") as f:
        return decode_bytes(f.read())


def parse_member_config():
    cfg_path = os.path.join(ROOT_DIR, "common", "MemberConfig.h")
    txt = read_text_file(cfg_path)
    info = {"id": "未配置", "name": "未配置", "role": "A", "configured": False}
    if not txt:
        return info
    m_id = re.search(r'#define\s+MINIOS_STUDENT_ID\s+"([^"]*)"', txt)
    m_name = re.search(r'#define\s+MINIOS_STUDENT_NAME\s+"([^"]*)"', txt)
    m_role = re.search(r'#define\s+MINIOS_MEMBER_ROLE\s+"([^"]*)"', txt)
    if m_id:
        info["id"] = m_id.group(1).strip()
    if m_name:
        info["name"] = m_name.group(1).strip()
    if m_role:
        info["role"] = m_role.group(1).strip()
    info["configured"] = (
        len(info["id"]) >= 6
        and info["id"] not in ("20240000", "unknown", "未配置")
        and info["name"] not in ("", "请填写你的姓名", "请填写本人姓名", "张三", "未配置")
    )
    return info

def get_owner_cache_path():
    home = os.environ.get("USERPROFILE") or os.environ.get("HOME") or os.path.expanduser("~")
    if not home:
        return ""
    return os.path.join(home, ".minios_owner")


def get_owner_cache_status(member=None):
    if member is None:
        member = parse_member_config()
    path = get_owner_cache_path()
    res = {
        "path": path,
        "exists": False,
        "saved_id": "",
        "saved_name": "",
        "saved_role": "",
        "mismatch": False,
    }
    if not path or not os.path.isfile(path):
        return res
    res["exists"] = True
    try:
        with open(path, "rb") as f:
            raw = f.read(512)
        line = decode_bytes(raw).splitlines()[0].strip() if raw else ""
        parts = line.split("|")
        if len(parts) >= 1:
            res["saved_id"] = parts[0].strip()
        if len(parts) >= 2:
            res["saved_name"] = parts[1].strip()
        if len(parts) >= 3:
            res["saved_role"] = parts[2].strip()
    except Exception:
        return res

    cur_id = (member.get("id") or "").strip()
    if res["saved_id"] and cur_id and cur_id != "未配置" and res["saved_id"] != cur_id:
        res["mismatch"] = True
    return res


def reset_owner_cache():
    member = parse_member_config()
    path = get_owner_cache_path()
    if not path:
        return {"ok": False, "error": "无法定位用户主目录"}
    try:
        if member.get("configured"):
            line = "%s|%s|%s\n" % (member["id"], member["name"], member["role"])
            enc = "gbk" if IS_WIN else "utf-8"
            try:
                data = line.encode(enc)
            except Exception:
                data = line.encode("utf-8")
            with open(path, "wb") as f:
                f.write(data)
            msg = "已将本机属主身份同步为 %s %s (%s)，后续运行不再弹出身份变更提醒。" % (
                member["id"], member["name"], member["role"])
        else:
            if os.path.isfile(path):
                os.remove(path)
            msg = "已清除本机历史属主记录，请完善 MemberConfig.h 后重新编译运行。"
        return {"ok": True, "owner": get_owner_cache_status(member), "msg": msg}
    except Exception as e:
        return {"ok": False, "error": "重置本机属主记录失败: %s" % str(e)}


def list_workloads():
    items = [
        {"id": "W1", "label": "W1 · 进程生命周期与死锁", "mode": "workload", "path": "workloads/w1_lifecycle_ipc.wk"},
        {"id": "W2", "label": "W2 · 虚拟内存缺页与换页", "mode": "workload", "path": "workloads/w2_vm_swap.wk"},
        {"id": "W3", "label": "W3 · 设备互斥与磁盘调度", "mode": "workload", "path": "workloads/w3_dev_disk.wk"},
        {"id": "W4", "label": "W4 · 公开综合优化负载 (Case 0)", "mode": "case", "case_id": "0"},
    ]
    wk_dir = os.path.join(ROOT_DIR, "workloads")
    known = set(i.get("path", "") for i in items)
    if os.path.isdir(wk_dir):
        for fn in sorted(os.listdir(wk_dir)):
            if fn.endswith(".wk"):
                rel = "workloads/" + fn
                if rel not in known:
                    items.append({"id": fn, "label": "自定义 · " + fn, "mode": "workload", "path": rel})
    return items


# ==================== 输出解析器（兼容学生版与教师版双格式） ====================

def parse_bench_metrics(text):
    patterns = {
        "workload": r"Workload=([^\s\r\n]+)",
        "total_cycles": r"TotalTicks=(\d+)",
        "completed": r"CompletedProcs=(\d+)",
        "avg_tat": r"AvgTurnaround=([0-9.]+)",
        "max_wtat": r"MaxWeightedTurnaround=([0-9.]+)",
        "mem_acc": r"MemAccesses=(\d+)",
        "pf": r"PageFaults=(\d+)",
        "fault_rate": r"FaultRate=([0-9.]+)%",
        "swap_out": r"SwapOut=(\d+)",
        "swap_in": r"SwapIn=(\d+)",
        "seek": r"TotalDiskSeek=(\d+)",
        "dl_det": r"DeadlocksDetected=(\d+)",
        "dl_rec": r"DeadlocksRecovered=(\d+)",
        "exec_cyc": r"ExecCycles=(\d+)",
        "mem_cyc": r"MemStallCycles=(\d+)",
        "irq_cyc": r"IrqCycles=(\d+)",
        "idle_cyc": r"IdleIoCycles=(\d+)",
        "tlb_miss": r"TLBMissRate=([0-9.]+)%",
        "dram_conf": r"DRAMConflicts=(\d+)",
        "ssd_gc": r"SSDGcStalls=(\d+)",
        "thermal": r"ThermalThrottles=(\d+)",
        "irq_overhead": r"IrqOverhead=(\d+)",
        "irq_reconf": r"IrqReconfCycles=(\d+)",
        "leak_f": r"Leaks:\s*Frames=(\d+)",
        "leak_l": r"Locks=(\d+)",
        "leak_d": r"DiskBlocks=(\d+)",
        "skipped": r"共跳过\s*(\d+)\s*条",
        "au_mmu_calls": r"MmuCalls=(\d+)",
        "au_mmu_stall": r"MmuStall=(\d+)",
        "au_disk_calls": r"DiskCalls=(\d+)",
        "au_irq_total": r"IrqTotal=(\d+)",
        "au_hal_ticks": r"HalTicks=(\d+)",
        "au_min_procs": r"MinProcs=(\d+)",
        "au_min_mmu": r"MinMmu=(\d+)",
        "au_min_disk": r"MinDisk=(\d+)",
        "au_min_exec": r"MinExec=(\d+)",
        "acct_spawned": r"Spawned=(\d+)",
        "acct_exited": r"Exited=(\d+)",
        "acct_avg_tat": r"AvgTat=([0-9.]+)",
        "acct_max_wtat": r"MaxWTat=([0-9.]+)",
        "acct_sum_svc": r"SumSvc=(\d+)",
    }
    float_keys = ("avg_tat", "max_wtat", "fault_rate", "tlb_miss", "acct_avg_tat", "acct_max_wtat")
    m = {}
    for k, pat in patterns.items():
        match = re.search(pat, text)
        if k == "workload":
            m[k] = match.group(1) if match else ""
        elif k in float_keys:
            m[k] = float(match.group(1)) if match else 0.0
        else:
            m[k] = int(match.group(1)) if match else 0
    m["has_hal_audit"] = ("HalAudit:" in text)
    m["has_bench"] = ("TotalTicks=" in text)
    return m


def parse_processes_dual(text, observed_map):
    """
    同时兼容两种 show p 输出：
    1) 学生版多行表: PID=1 PPID=0 Name=init State=RUNNING Lvl=0 PC=3/12
    2) 教师版单行态: [CPU] Tick=20 Policy=RR RunningPID=2 Name=parentApp PC=4 Level=Q0 QLeft=2 Done=1 AvgTAT=13.0
    """
    procs = []
    running_pid = -1
    cpu_policy = ""
    tick_hint = None

    # 格式 1：多行进程表
    pat_tbl = re.compile(
        r"PID=(\d+)\s+PPID=(-?\d+)\s+Name=([^\s]+)\s+State=([^\s]+)\s+Lvl=(\d+)\s+PC=(\d+)/(\d+)"
    )
    for m in pat_tbl.finditer(text):
        pid = int(m.group(1))
        pc = int(m.group(6))
        total = int(m.group(7))
        st = m.group(4)
        if st == "RUNNING":
            running_pid = pid
        item = {
            "pid": pid,
            "ppid": int(m.group(2)),
            "name": m.group(3),
            "state": st,
            "lvl": int(m.group(5)),
            "pc": pc,
            "code_len": total,
            "rem": max(0, total - pc),
        }
        procs.append(item)
        observed_map[pid] = dict(item)

    m_tick_tbl = re.search(r"Process Table\s*\(Tick=(\d+)\)", text)
    if m_tick_tbl:
        tick_hint = int(m_tick_tbl.group(1))

    if procs:
        return procs, running_pid, cpu_policy, tick_hint

    # 格式 2：单行 [CPU] 摘要
    m_cpu = re.search(
        r"\[CPU\]\s*Tick=(\d+)\s+Policy=([^\s]+)\s+RunningPID=(-?\d+)\s+Name=([^\s]+)\s+PC=(\d+)\s+Level=Q?(\d+)",
        text,
    )
    if m_cpu:
        tick_hint = int(m_cpu.group(1))
        cpu_policy = m_cpu.group(2)
        running_pid = int(m_cpu.group(3))
        rname = m_cpu.group(4)
        rpc = int(m_cpu.group(5))
        rlvl = int(m_cpu.group(6))
        if running_pid >= 0:
            prev = observed_map.get(running_pid, {"run_ticks": 0})
            observed_map[running_pid] = {
                "pid": running_pid,
                "ppid": 0,
                "name": rname,
                "state": "RUNNING",
                "lvl": rlvl,
                "pc": rpc,
                "code_len": 0,
                "rem": 0,
                "run_ticks": prev.get("run_ticks", 0) + 1,
            }
        # 将所有历史观测到的进程汇总为进程表（当前 running_pid 标 RUNNING，其余标 WAIT/IDLE）
        for pid in sorted(observed_map.keys()):
            entry = dict(observed_map[pid])
            entry["state"] = "RUNNING" if pid == running_pid else "WAIT/IDLE"
            procs.append(entry)

    return procs, running_pid, cpu_policy, tick_hint


def parse_memory_dual(text):
    """兼容学生版 Memory Frames 网格与教师版 [MEM] 摘要行。"""
    hdr = re.search(r"Memory Frames\s*\((\d+)/(\d+)\s+used,\s*Faults=(\d+)/(\d+)\)", text)
    summary = {
        "policy": "",
        "used": int(hdr.group(1)) if hdr else 0,
        "total": int(hdr.group(2)) if hdr else 0,
        "faults": int(hdr.group(3)) if hdr else 0,
        "accesses": int(hdr.group(4)) if hdr else 0,
        "fault_rate": 0.0,
        "swap_out": 0,
        "swap_in": 0,
        "frames": [],
    }
    pat = re.compile(r"Frame\[(\d+)\]\s+PID=(-?\d+)\s+Page=(-?\d+)\s+R=(\d+)\s+D=(\d+)")
    for m in pat.finditer(text):
        summary["frames"].append({
            "idx": int(m.group(1)),
            "pid": int(m.group(2)),
            "page": int(m.group(3)),
            "ref": int(m.group(4)),
            "dirty": int(m.group(5)),
        })
    if not hdr:
        m_mem = re.search(
            r"\[MEM\]\s*Policy=([^\s]+)\s+Used=(\d+)/(\d+)\s+Accesses=(\d+)\s+Faults=(\d+)\s+FaultRate=([0-9.]+)%\s+SwapOut=(\d+)\s+SwapIn=(\d+)",
            text,
        )
        if m_mem:
            summary["policy"] = m_mem.group(1)
            summary["used"] = int(m_mem.group(2))
            summary["total"] = int(m_mem.group(3))
            summary["accesses"] = int(m_mem.group(4))
            summary["faults"] = int(m_mem.group(5))
            summary["fault_rate"] = float(m_mem.group(6))
            summary["swap_out"] = int(m_mem.group(7))
            summary["swap_in"] = int(m_mem.group(8))
    return summary


def parse_devices_dual(text):
    """兼容学生版 Devices & Locks 与教师版 [DEV] ActiveLocks=... 行。"""
    hdr = re.search(r"(?:HeldLocks|ActiveLocks)=(\d+)", text)
    held_locks = int(hdr.group(1)) if hdr else 0
    devs = []
    pat_stu = re.compile(
        r"Dev\[(\d+)\]\s+([^\s]+)\s+ActivePID=(-?\d+)\s+Rem=(\d+)\s+Spool=(\d+)\s+Wait=(\d+)"
    )
    for m in pat_stu.finditer(text):
        devs.append({
            "dev_id": int(m.group(1)),
            "name": m.group(2),
            "active_pid": int(m.group(3)),
            "status": "BUSY(PID=%s)" % m.group(3) if int(m.group(3)) >= 0 else "IDLE",
            "rem": int(m.group(4)),
            "spool": int(m.group(5)),
            "wait": int(m.group(6)),
        })
    if not devs and "[DEV]" in text:
        pat_tea = re.compile(r"([A-Za-z0-9_-]+)=([A-Za-z0-9_:-]+)\(buf=(\d+),wait=(\d+)\)")
        for idx, m in enumerate(pat_tea.finditer(text)):
            st = m.group(2)
            apid = -1
            mp = re.search(r"(\d+)", st)
            if st.upper() != "IDLE" and mp:
                apid = int(mp.group(1))
            devs.append({
                "dev_id": idx,
                "name": m.group(1),
                "active_pid": apid,
                "status": st,
                "rem": 0,
                "spool": int(m.group(3)),
                "wait": int(m.group(4)),
            })
    return {"held_locks": held_locks, "devices": devs}


def parse_disks_dual(text):
    """兼容 [DISK#0] 与 [DISK #0] Policy=... 两种格式。"""
    disks = []
    pat = re.compile(
        r"\[DISK\s*#(\d+)\](?:\s+Policy=([^\s]+))?\s+Head=(\d+)\s+TotalSeek=(\d+)\s+Done=(\d+)\s+Queue=(\d+)\s+FreeBlks=(\d+)/(\d+)"
    )
    for m in pat.finditer(text):
        disks.append({
            "disk_id": int(m.group(1)),
            "policy": m.group(2) or "",
            "head": int(m.group(3)),
            "total_seek": int(m.group(4)),
            "done": int(m.group(5)),
            "queue": int(m.group(6)),
            "free_blks": int(m.group(7)),
            "total_blks": int(m.group(8)),
        })
    return disks


def collect_w4_diagnostics(m):
    tips = []
    if m.get("has_hal_audit", False):
        if m["mem_cyc"] < m["au_mmu_stall"]:
            tips.append("访存停顿周期(%d)低于硬件层观测值(%d)，请检查是否误改了 Kernel.cpp 中的 mem_stall_cycles_ 计费语句。" % (
                m["mem_cyc"], m["au_mmu_stall"]))
        if m["au_min_mmu"] > 0 and m["au_mmu_calls"] < m["au_min_mmu"]:
            tips.append("底层 MMU 访问次数(%d)低于当前工作负载最低要求(%d)，请检查是否遗漏或跳过了访存调用。" % (
                m["au_mmu_calls"], m["au_min_mmu"]))
        if m["au_min_exec"] > 0 and m["exec_cyc"] < m["au_min_exec"]:
            tips.append("有效指令执行周期(%d)低于最低指令数下限(%d)，请检查是否存在指令未执行即提前结束进程的情况。" % (
                m["exec_cyc"], m["au_min_exec"]))
        if m["au_min_disk"] > 0 and m["au_disk_calls"] < m["au_min_disk"]:
            tips.append("底层磁盘 I/O 调用次数(%d)低于最低要求(%d)，请检查磁盘请求是否全部经由硬件层计费。" % (
                m["au_disk_calls"], m["au_min_disk"]))
        if (m["au_min_procs"] > 0 and m["acct_spawned"] < m["au_min_procs"]) or m["acct_exited"] != m["completed"]:
            tips.append("进程创建/退出记账数量(创建=%d, 退出=%d)与统计完成数(%d)不一致，请检查退出回调流程。" % (
                m["acct_spawned"], m["acct_exited"], m["completed"]))
        elif m["completed"] > 0 and abs(m["avg_tat"] - m["acct_avg_tat"]) > 1.5:
            tips.append("平均周转时间(%.2f)与独立记账观测值(%.2f)存在偏差，请核对周转时间计算公式。" % (
                m["avg_tat"], m["acct_avg_tat"]))
    return tips


def build_bottleneck_hints(m, is_final=True):
    hints = []
    if not m or not m.get("has_bench"):
        return hints

    tot_raw = m["exec_cyc"] + m["mem_cyc"] + m["irq_cyc"] + m["idle_cyc"]
    if tot_raw == 0:
        hints.append({
            "level": "info",
            "title": "仿真已就绪 (Tick=0，尚未执行指令)",
            "detail": "点击「单步 +1」「+10 拍」或「运行到底」开始采集性能剖面与诊断数据。"
        })
        return hints

    if not is_final:
        hints.append({
            "level": "info",
            "title": "阶段性实时观测（仿真运行中）",
            "detail": "当前各项占比随时间动态变化，终态瓶颈归因与资源泄漏审计以仿真运行结束为准。"
        })

    tot = max(1, tot_raw)
    mem_pct = 100.0 * m["mem_cyc"] / tot
    irq_pct = 100.0 * m["irq_cyc"] / tot
    idle_pct = 100.0 * m["idle_cyc"] / tot
    sample_ready = is_final or (tot_raw >= 15)

    # 1. 访存硬件停顿 vs TLB 缺失率（解耦标题并加最小访存样本门槛，避免冷启动误报）
    if sample_ready and mem_pct >= 28.0:
        hints.append({
            "level": "warn",
            "title": "访存停顿占比偏高 (%.1f%%)" % mem_pct,
            "detail": "访存硬件停顿 %d 周期（TLB 缺失率 %.1f%%，DRAM 行冲突 %d 次）。建议检查硬件 ASID 开关与基于 Bank 的物理页框着色分配。" % (
                m["mem_cyc"], m["tlb_miss"], m["dram_conf"])
        })
    elif m["mem_acc"] >= 8 and m["tlb_miss"] >= 15.0:
        hints.append({
            "level": "warn",
            "title": "TLB 缺失率偏高 (%.1f%%, 访存=%d次)" % (m["tlb_miss"], m["mem_acc"]),
            "detail": "当前访存停顿占比 %.1f%%、DRAM 行冲突 %d 次。建议启用硬件 ASID 避免上下文切换全刷 TLB，并优化页框局部性。" % (
                mem_pct, m["dram_conf"])
        })

    # 2. 虚存缺页与换页抖动专项诊断
    if m["swap_out"] >= 4 or (m["pf"] >= 10 and m["fault_rate"] >= 30.0):
        if m["swap_out"] > 0:
            hints.append({
                "level": "warn",
                "title": "虚存缺页与脏页换出偏高 (PF=%d, 换出=%d / 换入=%d)" % (m["pf"], m["swap_out"], m["swap_in"]),
                "detail": "工作集超过物理页框上限且频繁写入脏页，导致反复磁盘换出/换入；建议优化页面置换策略（LRU / 改进型 CLOCK）以减少脏页淘汰。"
            })
        else:
            hints.append({
                "level": "warn",
                "title": "虚存高频缺页与干净页淘汰 (PF=%d, 缺页率=%.1f%%, 换出=0)" % (m["pf"], m["fault_rate"]),
                "detail": "物理页框紧缩引发频繁缺页与干净页淘汰（无脏页写回开销），建议核对工作集局部性与页面置换策略。"
            })

    # 3. SSD GC 与热节流专项诊断（校准阈值匹配真实压力负载）
    if m["thermal"] >= 1:
        hints.append({
            "level": "warn",
            "title": "触发 SSD 热节流与垃圾回收 (节流=%d次, GC=%d次)" % (m["thermal"], m["ssd_gc"]),
            "detail": "高频突发写使 SSD 温升越过热阈值并伴随写放大，建议引入写退避（Thermal Pacing）或冷热异构分流策略。"
        })
    elif m["ssd_gc"] >= 3:
        hints.append({
            "level": "warn" if m["ssd_gc"] >= 5 else "info",
            "title": "SSD 发生垃圾回收停顿 (GC=%d次, 节流=0次)" % m["ssd_gc"],
            "detail": "连续写突发触发了 SSD 垃圾回收停顿，但温控良好未触发热节流；可进一步平滑写入突发性以降低写放大与 GC 次数。"
        })

    # 4. APIC 中断服务与重配开销（按 irq_reconf 与缺页成因精准分支）
    if (sample_ready and irq_pct >= 15.0) or m["irq_reconf"] >= 16:
        if m["irq_reconf"] >= 16:
            hints.append({
                "level": "warn",
                "title": "APIC 中断重配开销显著 (总中断 %.1f%%, 重配=%d周期)" % (irq_pct, m["irq_reconf"]),
                "detail": "动态调整中断合并窗口过于频繁，触发较多重配惩罚，建议增大动态调整的冷却间隔。"
            })
        elif m["irq_reconf"] > 0:
            hints.append({
                "level": "info",
                "title": "中断服务开销显著 (%.1f%%, 重配=%d周期)" % (irq_pct, m["irq_reconf"]),
                "detail": "中断重配开销已受控（仅 %d 周期），主要开销来自密集 I/O 完成中断服务，可结合批次特征优化 APIC 中断合并窗口。" % m["irq_reconf"]
            })
        else:
            if m["pf"] >= 8 and m["mem_acc"] > 0:
                irq_detail = "当前无 APIC 重配惩罚，中断主要由高频缺页换入引发的磁盘完成中断构成，降低缺页率可同步削减中断开销。"
            else:
                irq_detail = "当前无 APIC 重配惩罚，中断开销主要来自密集磁盘/设备完成中断，可适当启用或调大中断合并窗口。"
            hints.append({
                "level": "info",
                "title": "I/O 中断服务占比偏高 (%.1f%%, 无重配惩罚)" % irq_pct,
                "detail": irq_detail
            })

    # 5. 高磁盘寻道与 I/O 等待空闲诊断
    if m["seek"] >= 1000:
        hints.append({
            "level": "warn" if m["seek"] >= 1800 else "info",
            "title": "磁盘累计寻道距离较高 (%d 磁道)" % m["seek"],
            "detail": "磁头跨磁道往返开销较大，建议核对 SCAN/LOOK 电梯调度与请求合并，减少极端磁道折返。"
        })
    if sample_ready and idle_pct >= 28.0:
        hints.append({
            "level": "info",
            "title": "I/O 等待空闲占比偏高 (%.1f%%)" % idle_pct,
            "detail": "磁盘寻道 %d 磁道，可结合锁优先级继承 / 短剩余时间调度与更优磁盘调度提升 CPU 与 I/O 并发重叠度。" % m["seek"]
        })

    # 6. 死锁检测与恢复专项提示
    if m["dl_det"] > 0:
        unrec = max(0, m["dl_det"] - m["dl_rec"])
        if unrec > 0:
            hints.append({
                "level": "error",
                "title": "存在未恢复的循环死锁 (已恢复 %d / 检测到 %d)" % (m["dl_rec"], m["dl_det"]),
                "detail": "部分进程仍处于互斥锁循环等待状态，请排查死锁恢复受害者选择与锁释放逻辑。"
            })
        else:
            hints.append({
                "level": "info",
                "title": "检测到循环死锁并已自动恢复 (%d/%d)" % (m["dl_rec"], m["dl_det"]),
                "detail": "死锁检测器识别到互斥锁循环等待并触发了受害者回滚/终止；实际系统可通过统一加锁顺序或锁超时避免死锁。"
            })

    # 7. 区分运行中活跃占用 vs 终态资源泄漏
    leaks = m["leak_f"] + m["leak_l"] + m["leak_d"]
    if leaks > 0:
        if is_final:
            hints.append({
                "level": "error",
                "title": "检测到资源泄漏 (页框=%d / 锁=%d / 磁盘块=%d)" % (m["leak_f"], m["leak_l"], m["leak_d"]),
                "detail": "全部进程结束后仍有未释放资源，请优先排查 FreeProcessMemory、锁释放与磁盘块回收路径。"
            })
        else:
            hints.append({
                "level": "info",
                "title": "当前活跃资源占用 (页框=%d / 锁=%d / 磁盘块=%d)" % (m["leak_f"], m["leak_l"], m["leak_d"]),
                "detail": "仿真尚在运行中，存活进程正常持有上述资源；仅在全部进程退出后仍未归零时判定为资源泄漏。"
            })

    if is_final and not hints:
        hints.append({
            "level": "ok",
            "title": "各子系统物理周期分布较均衡",
            "detail": "Exec=%.1f%%, Mem=%.1f%%, IRQ=%.1f%%, Idle=%.1f%%，零资源泄漏。" % (
                100.0 * m["exec_cyc"] / tot, mem_pct, irq_pct, idle_pct)
        })
    return hints


def compute_w4_score(m4):
    leaks = m4["leak_f"] + m4["leak_l"] + m4["leak_d"]
    if not m4.get("has_bench") or m4["skipped"] > 0 or m4["completed"] <= 0 or leaks > 0:
        return {
            "valid": False, "score": 0, "p_w4": 0.0,
            "gt": 0.0, "gr": 0.0, "gw": 0.0, "w_invalid": False, "grade": "未通过",
        }
    gt = (W4_BASE_T - m4["total_cycles"]) / W4_BASE_T
    gr = (W4_BASE_R - m4["avg_tat"]) / W4_BASE_R
    w_invalid = (m4["max_wtat"] < 1.0)
    gw = 0.0 if w_invalid else ((W4_BASE_W - m4["max_wtat"]) / W4_BASE_W)
    gw4 = 0.50 * gt + 0.30 * gr + 0.20 * gw
    s_w4 = max(0, min(100, int(round(60.0 + 200.0 * gw4))))
    if s_w4 >= 90:
        grade = "卓越"
    elif s_w4 >= 80:
        grade = "优秀"
    elif s_w4 >= 65:
        grade = "良好"
    else:
        grade = "待优化"
    return {
        "valid": True, "score": s_w4, "p_w4": round(gw4 * 100.0, 2),
        "gt": round(gt * 100.0, 2), "gr": round(gr * 100.0, 2), "gw": round(gw * 100.0, 2),
        "w_invalid": w_invalid, "grade": grade,
    }


# ==================== 交互式仿真会话管理器 ====================

class SimSessionManager:
    """
    通过标准管道零侵入控制 minios.exe --interactive：
    - 逐 Tick 步进（step 1 循环）以保证甘特图与事件轨 100% 精确；
    - 通过检测 Tick 是否继续推进来精准判定 kernel.IsFinished()，彻底解决“不停机”问题。
    """

    PROMPT_RE = re.compile(r"MiniOS\[t=(\d+)\]>\s*$")

    def __init__(self):
        self.lock = threading.Lock()
        self.proc = None
        self.workload_id = None
        self.workload_label = ""
        self.finished = False
        self.snapshots = []
        self.observed_procs = {}
        self.console_lines = []
        self.last_deadlock = None

    def _close_proc_unlocked(self):
        if self.proc is not None:
            try:
                if self.proc.poll() is None:
                    try:
                        self.proc.stdin.write(b"quit\n")
                        self.proc.stdin.flush()
                    except Exception:
                        pass
                    try:
                        self.proc.wait(timeout=1.0)
                    except Exception:
                        self.proc.kill()
            except Exception:
                pass
            self.proc = None

    def _read_until_prompt_unlocked(self, timeout=6.0):
        buf = bytearray()
        deadline = time.time() + timeout
        while time.time() < deadline:
            if self.proc is None:
                break
            ch = self.proc.stdout.read(1)
            if not ch:
                break
            buf.extend(ch)
            if ch == b" " and buf.endswith(b"]> "):
                txt = decode_bytes(bytes(buf))
                m = self.PROMPT_RE.search(txt)
                if m:
                    return txt, True, int(m.group(1))
            elif ch == b"\n":
                if self.proc.poll() is not None:
                    rest = self.proc.stdout.read()
                    if rest:
                        buf.extend(rest)
                    txt = decode_bytes(bytes(buf))
                    return txt, False, None
        txt = decode_bytes(bytes(buf))
        m = self.PROMPT_RE.search(txt)
        alive = (self.proc is not None and self.proc.poll() is None)
        return txt, bool(m) and alive, (int(m.group(1)) if m else None)

    def _send_cmd_unlocked(self, cmd, timeout=6.0):
        if self.proc is None or self.proc.poll() is not None:
            return "", False, None
        self.proc.stdin.write((cmd + "\n").encode("utf-8"))
        self.proc.stdin.flush()
        out, has_prompt, prompt_tick = self._read_until_prompt_unlocked(timeout=timeout)
        cleaned = self.PROMPT_RE.sub("", out).strip()
        return cleaned, has_prompt, prompt_tick

    def _capture_snapshot_unlocked(self, prompt_tick=None, fast_forward=False, note_text=""):
        out_status, ok1, pt1 = self._send_cmd_unlocked("status")
        out_p, _, _ = self._send_cmd_unlocked("show p")
        out_m, _, _ = self._send_cmd_unlocked("show m")
        out_dev, _, _ = self._send_cmd_unlocked("show dev")
        out_disk, ok5, pt5 = self._send_cmd_unlocked("show i")

        metrics = parse_bench_metrics(out_status)
        procs, running_pid, cpu_policy, tick_hint = parse_processes_dual(out_p, self.observed_procs)
        mem = parse_memory_dual(out_m)
        devs = parse_devices_dual(out_dev)
        disks = parse_disks_dual(out_disk)

        tick = metrics.get("total_cycles", 0)
        for cand in (prompt_tick, pt5, pt1, tick_hint):
            if cand is not None and cand >= tick:
                tick = cand

        prev = self.snapshots[-1] if self.snapshots else None
        pm = prev["metrics"] if prev else None
        delta = {
            "ticks": max(0, tick - prev["tick"]) if prev else 0,
            "pf": max(0, metrics["pf"] - pm["pf"]) if pm else 0,
            "swap_out": max(0, metrics["swap_out"] - pm["swap_out"]) if pm else 0,
            "swap_in": max(0, metrics["swap_in"] - pm["swap_in"]) if pm else 0,
            "seek": max(0, metrics["seek"] - pm["seek"]) if pm else 0,
            "ssd_gc": max(0, metrics["ssd_gc"] - pm["ssd_gc"]) if pm else 0,
            "thermal": max(0, metrics["thermal"] - pm["thermal"]) if pm else 0,
            "irq_cyc": max(0, metrics["irq_cyc"] - pm["irq_cyc"]) if pm else 0,
            "mem_cyc": max(0, metrics["mem_cyc"] - pm["mem_cyc"]) if pm else 0,
            "dl_det": max(0, metrics["dl_det"] - pm["dl_det"]) if pm else 0,
        }

        snap = {
            "index": len(self.snapshots),
            "tick": tick,
            "fast_forward": fast_forward,
            "running_pid": running_pid,
            "cpu_policy": cpu_policy,
            "metrics": metrics,
            "delta": delta,
            "procs": procs,
            "mem": mem,
            "devs": devs,
            "disks": disks,
            "is_final": False,
            "hints": build_bottleneck_hints(metrics, is_final=False),
            "note": note_text,
        }
        self.snapshots.append(snap)
        if not ok1 or not ok5:
            self.finished = True
            self._finalize_last_snapshot_unlocked()
        return snap

    def _finalize_last_snapshot_unlocked(self):
        if self.snapshots:
            last = self.snapshots[-1]
            if not last.get("is_final"):
                last["is_final"] = True
                last["hints"] = build_bottleneck_hints(last["metrics"], is_final=True)

    def start(self, workload_id):
        with self.lock:
            self._close_proc_unlocked()
            exe = find_minios_exe()
            if not os.path.isfile(exe):
                return {"ok": False, "error": "未找到编译后的可执行文件 minios.exe，请先在 Dev-C++ 中按 F9 编译。"}

            wls = {w["id"]: w for w in list_workloads()}
            wl = wls.get(workload_id, wls["W1"])
            cmd = [exe, "--interactive"]
            if wl["mode"] == "case":
                cmd += ["--case", str(wl["case_id"])]
            else:
                cmd += ["--workload", os.path.join(ROOT_DIR, wl["path"])]

            try:
                self.proc = subprocess.Popen(
                    cmd,
                    cwd=ROOT_DIR,
                    stdin=subprocess.PIPE,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT,
                    bufsize=0,
                )
            except Exception as e:
                return {"ok": False, "error": "启动 MiniOS 失败: %s" % str(e)}

            self.workload_id = wl["id"]
            self.workload_label = wl["label"]
            self.finished = False
            self.snapshots = []
            self.observed_procs = {}
            self.console_lines = []
            self.last_deadlock = None

            boot_out, has_prompt, pt = self._read_until_prompt_unlocked(timeout=6.0)
            boot_clean = self.PROMPT_RE.sub("", boot_out).strip()
            if boot_clean:
                self.console_lines.append(boot_clean)
            if not has_prompt:
                self._close_proc_unlocked()
                return {
                    "ok": False,
                    "error": "MiniOS 未能进入交互模式（可能是 MemberConfig.h 未填或工作负载路径错误）。\n" + boot_clean,
                }

            snap = self._capture_snapshot_unlocked(prompt_tick=pt)
            return {
                "ok": True,
                "workload_id": self.workload_id,
                "workload_label": self.workload_label,
                "finished": self.finished,
                "snapshot": snap,
                "snapshots": self.snapshots,
                "console": self.console_lines[-40:],
            }

    def step(self, n=1):
        n = max(1, min(100, int(n)))
        with self.lock:
            if self.finished or self.proc is None or self.proc.poll() is not None:
                self.finished = True
                return {
                    "ok": True,
                    "finished": True,
                    "advanced": 0,
                    "snapshot": self.snapshots[-1] if self.snapshots else None,
                    "snapshots": self.snapshots,
                    "console": self.console_lines[-40:],
                }

            advanced_total = 0
            # n <= 25 时逐周期采样，确保甘特图与事件轨 100% 忠实还原每个 Tick
            sub_steps = n if n <= 25 else 1
            step_size = 1 if n <= 25 else n
            is_ff = (step_size > 1)

            for _ in range(sub_steps):
                prev_tick = self.snapshots[-1]["tick"] if self.snapshots else 0
                out, has_prompt, pt = self._send_cmd_unlocked("step %d" % step_size, timeout=10.0)
                if out:
                    self.console_lines.append("[step %d] %s" % (step_size, out))

                # 精确停机判定：如果 prompt 里的 Tick 没有前进，说明 kernel.IsFinished() 已触发
                if pt is not None and pt <= prev_tick:
                    self.finished = True
                    self.console_lines.append("[MiniOS Studio] 检测到内核时钟停止推进 (Tick=%d)，仿真已完成并自动停机。" % prev_tick)
                    break

                if has_prompt:
                    snap = self._capture_snapshot_unlocked(prompt_tick=pt, fast_forward=is_ff)
                    actual_adv = snap["tick"] - prev_tick
                    if actual_adv <= 0:
                        # 回滚重复帧并停机
                        self.snapshots.pop()
                        self.finished = True
                        self.console_lines.append("[MiniOS Studio] 仿真已完成并自动停机 (Tick=%d)。" % prev_tick)
                        break
                    advanced_total += actual_adv
                    if actual_adv < step_size:
                        # 步进中途已停机
                        self.finished = True
                        self.console_lines.append("[MiniOS Studio] 仿真已在 Tick=%d 完成并自动停机。" % snap["tick"])
                        break
                else:
                    self.finished = True
                    break

            if self.finished:
                self._finalize_last_snapshot_unlocked()
            return {
                "ok": True,
                "finished": self.finished,
                "advanced": advanced_total,
                "snapshot": self.snapshots[-1] if self.snapshots else None,
                "snapshots": self.snapshots,
                "console": self.console_lines[-40:],
            }

    def run_to_end(self):
        """自适应密采样运行到底：保留完整时间轴数据，彻底避免甘特图空白或被压扁到左侧。"""
        with self.lock:
            if self.finished or self.proc is None or self.proc.poll() is not None:
                self.finished = True
                return {
                    "ok": True,
                    "finished": True,
                    "snapshot": self.snapshots[-1] if self.snapshots else None,
                    "snapshots": self.snapshots,
                    "console": self.console_lines[-40:],
                }

            max_iters = 900
            for _ in range(max_iters):
                prev_tick = self.snapshots[-1]["tick"] if self.snapshots else 0
                # 前 120 帧逐周期采样，其后平滑过渡到 step 2 / step 4，兼顾 W4 速度与完整可视化
                cur_len = len(self.snapshots)
                step_sz = 1 if cur_len < 120 else (2 if cur_len < 300 else 4)
                out, has_prompt, pt = self._send_cmd_unlocked("step %d" % step_sz, timeout=10.0)
                if pt is not None and pt <= prev_tick:
                    self.finished = True
                    break
                if has_prompt:
                    snap = self._capture_snapshot_unlocked(prompt_tick=pt, fast_forward=False)
                    actual_adv = snap["tick"] - prev_tick
                    if actual_adv <= 0:
                        self.snapshots.pop()
                        self.finished = True
                        break
                    if actual_adv < step_sz:
                        self.finished = True
                        break
                else:
                    self.finished = True
                    break

            final_tick = self.snapshots[-1]["tick"] if self.snapshots else 0
            self.console_lines.append("[run_to_end] 已采样运行至仿真结束 (Tick=%d, 共 %d 帧)。" % (final_tick, len(self.snapshots)))
            self._close_proc_unlocked()
            self.finished = True
            self._finalize_last_snapshot_unlocked()
            return {
                "ok": True,
                "finished": True,
                "snapshot": self.snapshots[-1] if self.snapshots else None,
                "snapshots": self.snapshots,
                "console": self.console_lines[-40:],
            }

    def check_deadlock(self):
        with self.lock:
            if self.proc is None or self.proc.poll() is not None:
                return {"ok": False, "error": "当前仿真未处于活动状态。"}
            out, _, _ = self._send_cmd_unlocked("check_dl", timeout=5.0)
            detected = ("Cycle detected" in out) or ("检测到死锁" in out)
            self.last_deadlock = {"detected": detected, "raw": out}
            self.console_lines.append("[check_dl] " + (out or "(no output)"))
            return {"ok": True, "detected": detected, "raw": out, "console": self.console_lines[-40:]}

    def add_note(self, msg):
        msg = (msg or "").strip().replace("\r", " ").replace("\n", " ")
        if not msg:
            return {"ok": False, "error": "笔记内容不能为空。"}
        with self.lock:
            if self.proc is None or self.proc.poll() is not None:
                return {"ok": False, "error": "请先启动交互仿真会话，再写入调试笔记。"}
            out, _, _ = self._send_cmd_unlocked("note " + msg, timeout=5.0)
            self.console_lines.append("[note] %s -> %s" % (msg, out))
            if self.snapshots:
                self.snapshots[-1]["note"] = msg
            return {"ok": True, "raw": out, "console": self.console_lines[-40:]}

    def stop(self):
        with self.lock:
            self._close_proc_unlocked()
            self.finished = True
            return {"ok": True}


# ==================== 自检、硬件探测与历史遥测（只读） ====================

SESSION_ACCEPT_RUNS = []
ACCEPT_LOCK = threading.Lock()


def run_minios_batch(args, timeout=25.0):
    exe = find_minios_exe()
    if not os.path.isfile(exe):
        return -1, "未找到可执行文件: %s（请先在 Dev-C++ 中按 F9 编译）" % exe
    try:
        proc = subprocess.run([exe] + args, cwd=ROOT_DIR, capture_output=True, timeout=timeout)
        out = decode_bytes(proc.stdout) + ("\n" + decode_bytes(proc.stderr) if proc.stderr else "")
        return proc.returncode, out
    except subprocess.TimeoutExpired:
        return -2, "运行超时（>%ds），请检查是否存在死循环或阻塞未唤醒。" % int(timeout)
    except Exception as e:
        return -3, "执行异常: %s" % str(e)


def run_full_acceptance():
    with ACCEPT_LOCK:
        exe = find_minios_exe()
        if not os.path.isfile(exe):
            return {"ok": False, "error": "未找到 minios.exe，请先在 Dev-C++ 中按 F9 编译项目。"}

        checks = []

        def add_check(wl, name, pts, cond, detail):
            checks.append({
                "wl": wl, "name": name, "pts": pts,
                "earned": pts if cond else 0, "passed": bool(cond), "detail": detail,
            })

        rc1, out1 = run_minios_batch(["--workload", os.path.join(ROOT_DIR, "workloads", "w1_lifecycle_ipc.wk")])
        m1 = parse_bench_metrics(out1)
        ok1 = (rc1 == 0 and m1["skipped"] == 0 and m1["completed"] >= 3 and m1["total_cycles"] > 0)
        add_check("W1", "进程创建与 fork/wait 调度", 8, ok1, "Comp=%d, Cycles=%d, Skip=%d" % (m1["completed"], m1["total_cycles"], m1["skipped"]))
        add_check("W1", "死锁检测与自动恢复", 6, ok1 and m1["dl_det"] >= 1 and m1["dl_rec"] >= 1, "Det=%d, Rec=%d" % (m1["dl_det"], m1["dl_rec"]))
        add_check("W1", "进程退出零资源泄漏", 6, ok1 and (m1["leak_f"] + m1["leak_l"] + m1["leak_d"]) == 0, "Leaks=%d/%d/%d" % (m1["leak_f"], m1["leak_l"], m1["leak_d"]))

        rc2, out2 = run_minios_batch(["--workload", os.path.join(ROOT_DIR, "workloads", "w2_vm_swap.wk")])
        m2 = parse_bench_metrics(out2)
        ok2 = (rc2 == 0 and m2["skipped"] == 0 and m2["mem_acc"] >= 20 and m2["pf"] >= 4 and m2["completed"] >= 2)
        add_check("W2", "缺页中断捕获与指令重执", 10, ok2, "Acc=%d, PF=%d, Comp=%d" % (m2["mem_acc"], m2["pf"], m2["completed"]))
        add_check("W2", "脏页换出与对换区换入", 6, ok2 and m2["swap_out"] >= 1 and m2["swap_in"] >= 1, "Out=%d, In=%d" % (m2["swap_out"], m2["swap_in"]))
        add_check("W2", "虚拟内存零页框泄漏", 4, ok2 and (m2["leak_f"] + m2["leak_l"] + m2["leak_d"]) == 0, "Leaks=%d/%d/%d" % (m2["leak_f"], m2["leak_l"], m2["leak_d"]))

        rc3, out3 = run_minios_batch(["--workload", os.path.join(ROOT_DIR, "workloads", "w3_dev_disk.wk")])
        m3 = parse_bench_metrics(out3)
        ok3 = (rc3 == 0 and m3["skipped"] == 0 and m3["completed"] >= 2 and m3["seek"] > 0)
        add_check("W3", "设备互斥与磁盘 I/O 调度", 12, ok3, "Comp=%d, Seek=%d, Skip=%d" % (m3["completed"], m3["seek"], m3["skipped"]))
        add_check("W3", "磁盘块位示图零泄漏", 8, ok3 and (m3["leak_f"] + m3["leak_l"] + m3["leak_d"]) == 0, "Leaks=%d/%d/%d" % (m3["leak_f"], m3["leak_l"], m3["leak_d"]))

        func_score = sum(c["earned"] for c in checks)
        pass_cnt = sum(1 for c in checks if c["passed"])

        rc4, out4 = run_minios_batch(["--case", "0"])
        m4 = parse_bench_metrics(out4)
        w4_eval = compute_w4_score(m4)
        w4_tips = collect_w4_diagnostics(m4)
        hints = build_bottleneck_hints(m4, is_final=True)

        ts = time.strftime("%H:%M:%S")
        record = {
            "id": "session_%d" % (len(SESSION_ACCEPT_RUNS) + 1),
            "label": "本次会话 #%d (%s)" % (len(SESSION_ACCEPT_RUNS) + 1, ts),
            "timestamp": time.strftime("%Y-%m-%d %H:%M:%S"),
            "func_score": func_score,
            "pass_cnt": pass_cnt,
            "fail_cnt": len(checks) - pass_cnt,
            "checks": checks,
            "w4_metrics": m4,
            "w4_eval": w4_eval,
            "w4_tips": w4_tips,
            "hints": hints,
            "raw_w4": out4,
            "baseline": {"T": W4_BASE_T, "R": W4_BASE_R, "W": W4_BASE_W},
        }
        SESSION_ACCEPT_RUNS.append(record)
        return {"ok": True, "result": record}


def find_gpp():
    gpp = shutil.which("g++")
    if gpp:
        return gpp
    if IS_WIN:
        candidates = [
            r"C:\Program Files (x86)\Dev-Cpp\MinGW64\bin\g++.exe",
            r"C:\Program Files\Dev-Cpp\MinGW64\bin\g++.exe",
            r"D:\Dev-Cpp\MinGW64\bin\g++.exe",
            r"C:\Dev-Cpp\MinGW64\bin\g++.exe",
        ]
        for c in candidates:
            if os.path.isfile(c):
                return c
    return None


def run_hardware_probe(recompile=True):
    probe_src = os.path.join(ROOT_DIR, "probe", "hw_probe_demo.cpp")
    probe_exe = find_probe_exe()
    compile_log = ""

    if recompile or not os.path.isfile(probe_exe):
        if not os.path.isfile(probe_src):
            return {"ok": False, "error": "未找到 probe/hw_probe_demo.cpp"}
        gpp = find_gpp()
        if gpp:
            target_exe = os.path.join(ROOT_DIR, "probe", "hw_probe_demo.exe" if IS_WIN else "hw_probe_demo")
            cmd = [gpp, "-std=c++11", "-O2", "-I" + ROOT_DIR, probe_src, "-o", target_exe]
            if not IS_WIN:
                cmd.append("-ldl")
            cproc = subprocess.run(cmd, cwd=ROOT_DIR, capture_output=True, timeout=30)
            compile_log = decode_bytes(cproc.stdout) + decode_bytes(cproc.stderr)
            if cproc.returncode == 0:
                probe_exe = target_exe
            elif not os.path.isfile(probe_exe):
                return {"ok": False, "error": "编译 hw_probe_demo.cpp 失败:\n" + compile_log}
        elif not os.path.isfile(probe_exe):
            return {"ok": False, "error": "未找到 g++ 编译器且尚未编译 hw_probe_demo，请先在 Dev-C++ 中编译 probe/hw_probe_demo.cpp。"}

    try:
        proc = subprocess.run([probe_exe], cwd=ROOT_DIR, capture_output=True, timeout=20)
        raw = decode_bytes(proc.stdout) + ("\n" + decode_bytes(proc.stderr) if proc.stderr else "")
    except Exception as e:
        return {"ok": False, "error": "运行硬件探测程序失败: %s" % str(e)}

    # 兼容默认 hw_probe_demo.cpp 格式：工作集=2 页 | 总完成时间=48 | TLB命中=38 | TLB未命中=2
    ws_series = []
    for m in re.finditer(
        r"工作集\s*=\s*(\d+)\s*页[^\r\n]*?总完成时间\s*=\s*([0-9.]+)(?:[^\r\n]*?TLB命中\s*=\s*(\d+)[^\r\n]*?TLB未命中\s*=\s*(\d+))?",
        raw,
    ):
        ws = int(m.group(1))
        tot = float(m.group(2))
        hits = int(m.group(3)) if m.group(3) else 0
        miss = int(m.group(4)) if m.group(4) else 0
        acc = hits + miss
        avg = round(tot / acc, 2) if acc > 0 else round(tot, 2)
        ws_series.append({"ws": ws, "avg_cycles": avg, "total_cycles": tot})
    if not ws_series:
        for m in re.finditer(r"(?:工作集|WS|ws)\s*[=:]\s*(\d+)[^\r\n]*?(?:平均|avg)[^\d]*([0-9.]+)", raw, re.I):
            ws_series.append({"ws": int(m.group(1)), "avg_cycles": float(m.group(2)), "total_cycles": float(m.group(2))})

    disk_series = []
    for m in re.finditer(r"Disk\s*(\d+)\s*\(([^)]+)\)\s*[:=]\s*([0-9.]+)\s*cycles", raw, re.I):
        disk_series.append({"label": "D%s %s" % (m.group(1), m.group(2).strip()), "cycles": float(m.group(3))})

    irq_series = []
    for m in re.finditer(r"(?:合并窗口|window|w)\s*[=:]\s*(\d+)\s*[:=]\s*([0-9.]+)\s*cycles", raw, re.I):
        irq_series.append({"window": int(m.group(1)), "cycles": float(m.group(2))})

    return {
        "ok": True,
        "compile_log": compile_log.strip(),
        "raw": raw,
        "parsed": {
            "ws_series": ws_series,
            "disk_series": disk_series,
            "irq_series": irq_series,
        },
    }


def read_local_telemetry_history():
    """仅以只读方式解析 log/rt_*.log 中的真实 BOOT/FINISH 事件，绝不修改任何日志。"""
    log_dir = os.path.join(ROOT_DIR, "log")
    w4_points = []
    stats = {"files": 0, "total_events": 0, "interactive": 0, "w4_runs": 0}
    if os.path.isdir(log_dir):
        files = sorted(glob.glob(os.path.join(log_dir, "rt_*.log")))
        stats["files"] = len(files)
        for fp in files:
            txt = read_text_file(fp)
            for line in txt.splitlines():
                line = line.strip()
                if not line or not line.startswith("{"):
                    continue
                try:
                    ev = json.loads(line)
                except Exception:
                    continue
                stats["total_events"] += 1
                etype = str(ev.get("ev") or ev.get("event") or "").upper()
                data = ev.get("data") if isinstance(ev.get("data"), dict) else ev
                if etype == "BOOT":
                    if data.get("mode") == "interactive":
                        stats["interactive"] += 1
                elif etype in ("FINISH", "BENCH_DONE"):
                    wl = str(data.get("wl") or data.get("workload") or "")
                    if "W4" in wl or "case0" in wl.lower():
                        stats["w4_runs"] += 1
                        T = int(data.get("ticks", 0) or 0)
                        R = float(data.get("avg_tat", 0.0) or 0.0)
                        W = float(data.get("max_wtat", 0.0) or 0.0)
                        if T > 0:
                            pseudo_m = {
                                "has_bench": True,
                                "skipped": int(data.get("skipped", 0) or 0),
                                "completed": int(data.get("procs", data.get("completed", 1)) or 1),
                                "leak_f": int(data.get("leak_f", 0) or 0),
                                "leak_l": int(data.get("leak_l", 0) or 0),
                                "leak_d": int(data.get("leak_d", 0) or 0),
                                "total_cycles": T,
                                "avg_tat": R,
                                "max_wtat": W,
                            }
                            ev_sc = compute_w4_score(pseudo_m)
                            w4_points.append({
                                "id": "log_%d" % len(w4_points),
                                "label": "日志 #%d (%s)" % (len(w4_points) + 1, str(ev.get("ts", ""))[-8:]),
                                "ts": ev.get("ts", ""),
                                "T": T, "R": R, "W": W,
                                "score": ev_sc["score"],
                                "p_w4": ev_sc["p_w4"],
                                "exec_cyc": data.get("exec"),
                                "mem_cyc": data.get("mem"),
                                "irq_cyc": data.get("irq"),
                                "idle_cyc": data.get("idle"),
                                "tlb_miss": data.get("tlb_miss"),
                                "dram_conf": data.get("dram_conf"),
                                "ssd_gc": data.get("ssd_gc"),
                                "thermal": data.get("throt"),
                                "irq_reconf": data.get("reconf"),
                                "source": "log",
                            })
    session_list = []
    for r in SESSION_ACCEPT_RUNS:
        m4 = r["w4_metrics"]
        session_list.append({
            "id": r["id"], "label": r["label"], "ts": r["timestamp"],
            "func_score": r["func_score"],
            "T": m4["total_cycles"], "R": m4["avg_tat"], "W": m4["max_wtat"],
            "score": r["w4_eval"]["score"], "p_w4": r["w4_eval"]["p_w4"],
            "exec_cyc": m4["exec_cyc"], "mem_cyc": m4["mem_cyc"],
            "irq_cyc": m4["irq_cyc"], "idle_cyc": m4["idle_cyc"],
            "tlb_miss": m4["tlb_miss"], "dram_conf": m4["dram_conf"],
            "ssd_gc": m4["ssd_gc"], "thermal": m4["thermal"], "irq_reconf": m4["irq_reconf"],
            "source": "session",
        })
    return {
        "ok": True,
        "log_stats": stats,
        "log_w4_points": w4_points[-50:],
        "session_runs": session_list,
        "baseline": {
            "id": "baseline", "label": "教材基准锚点 (S0/W4)",
            "T": W4_BASE_T, "R": W4_BASE_R, "W": W4_BASE_W, "score": 60, "p_w4": 0.0,
        },
    }


# ==================== 内嵌前端 UI（方案 B：专业剖析工作台 v2） ====================

HTML_PAGE = r"""<!DOCTYPE html>
<html lang="zh-CN" data-theme="light">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>MiniOS Studio · 专业剖析工作台</title>
<style>
:root {
  --bg: #f8fafc;
  --surface: #ffffff;
  --surface-2: #f1f5f9;
  --border: #e2e8f0;
  --border-strong: #cbd5e1;
  --text: #0f172a;
  --text-muted: #64748b;
  --primary: #4f46e5;
  --primary-soft: #eef2ff;
  --primary-hover: #4338ca;
  --ok: #10b981;
  --ok-soft: #ecfdf5;
  --warn: #f59e0b;
  --warn-soft: #fffbeb;
  --err: #ef4444;
  --err-soft: #fef2f2;
  --cyan: #06b6d4;
  --shadow: 0 1px 3px rgba(15,23,42,.06), 0 1px 2px rgba(15,23,42,.04);
  --radius: 10px;
  --mono: ui-monospace, SFMono-Regular, Menlo, Monaco, Consolas, "Liberation Mono", monospace;
  --sans: -apple-system, BlinkMacSystemFont, "Segoe UI", "PingFang SC", "Microsoft YaHei", sans-serif;
}
[data-theme="dark"] {
  --bg: #0b1120;
  --surface: #111827;
  --surface-2: #1e293b;
  --border: #1f2937;
  --border-strong: #334155;
  --text: #f1f5f9;
  --text-muted: #94a3b8;
  --primary: #6366f1;
  --primary-soft: rgba(99,102,241,.16);
  --primary-hover: #818cf8;
  --ok: #34d399;
  --ok-soft: rgba(16,185,129,.14);
  --warn: #fbbf24;
  --warn-soft: rgba(245,158,11,.15);
  --err: #f87171;
  --err-soft: rgba(239,68,68,.15);
  --cyan: #22d3ee;
  --shadow: 0 1px 3px rgba(0,0,0,.35);
}
* { box-sizing: border-box; }
html, body { margin: 0; padding: 0; height: 100%; background: var(--bg); color: var(--text); font-family: var(--sans); font-size: 13px; line-height: 1.5; overflow: hidden; }
.num { font-family: var(--mono); font-variant-numeric: tabular-nums; }

.topbar {
  height: 54px; background: var(--surface); border-bottom: 1px solid var(--border);
  display: flex; align-items: center; justify-content: space-between; padding: 0 16px; gap: 12px;
}
.brand { display: flex; align-items: center; gap: 8px; font-weight: 700; font-size: 14px; white-space: nowrap; min-width: 0; }
.brand-title { overflow: hidden; text-overflow: ellipsis; }
.brand-icon {
  width: 28px; height: 28px; border-radius: 7px; background: var(--primary); color: #fff;
  display: grid; place-items: center; font-family: var(--mono); font-size: 12px; font-weight: 800;
}
.tag {
  display: inline-flex; align-items: center; gap: 5px; padding: 2px 8px; border-radius: 999px;
  font-size: 11px; font-weight: 600; background: var(--surface-2); color: var(--text-muted); border: 1px solid var(--border);
}
.tag.ok { background: var(--ok-soft); color: var(--ok); border-color: transparent; }
.tag.warn { background: var(--warn-soft); color: var(--warn); border-color: transparent; }
.tag.err { background: var(--err-soft); color: var(--err); border-color: transparent; }
.tag.primary { background: var(--primary-soft); color: var(--primary); border-color: transparent; }

.tabs { display: flex; flex-shrink: 0; background: var(--surface-2); padding: 3px; border-radius: 9px; border: 1px solid var(--border); gap: 2px; }
.tab-btn {
  border: none; background: transparent; color: var(--text-muted); font-size: 12.5px; font-weight: 600;
  padding: 5px 13px; border-radius: 6px; cursor: pointer; transition: all .15s; white-space: nowrap;
}
.tab-btn:hover { color: var(--text); }
.tab-btn.active { background: var(--surface); color: var(--primary); box-shadow: var(--shadow); }

.top-actions { display: flex; flex-shrink: 0; align-items: center; gap: 8px; }
.btn-pill-warn {
  display: inline-flex; align-items: center; gap: 4px; padding: 2px 8px; border-radius: 999px;
  border: 1px solid var(--warn); background: var(--warn-soft); color: var(--warn);
  font-size: 11px; font-weight: 700; cursor: pointer; white-space: nowrap; transition: all .15s; flex-shrink: 0;
}
.btn-pill-warn:hover { background: var(--warn); color: #fff; }
.btn {
  display: inline-flex; align-items: center; gap: 6px; padding: 6px 12px; border-radius: 7px;
  border: 1px solid var(--border-strong); background: var(--surface); color: var(--text);
  font-size: 12.5px; font-weight: 600; cursor: pointer; transition: all .15s; white-space: nowrap;
}
.btn:hover { border-color: var(--primary); color: var(--primary); }
.btn:disabled { opacity: .45; cursor: not-allowed; }
.btn.primary { background: var(--primary); color: #fff; border-color: var(--primary); }
.btn.primary:hover { background: var(--primary-hover); color: #fff; }
.btn.ok { background: var(--ok); color: #fff; border-color: var(--ok); }
.btn.ok:hover { filter: brightness(0.95); color: #fff; }
.btn.sm { padding: 4px 9px; font-size: 12px; }

select, input[type="text"] {
  background: var(--surface); color: var(--text); border: 1px solid var(--border-strong);
  border-radius: 7px; padding: 5px 9px; font-size: 12.5px; outline: none;
}
select:focus, input[type="text"]:focus { border-color: var(--primary); }

.view { display: none; height: calc(100vh - 54px - 28px); overflow: auto; }
.view.active { display: block; }
#view-sim.active { display: flex; flex-direction: column; overflow: hidden; }

.sim-toolbar {
  flex-shrink: 0; background: var(--surface); border-bottom: 1px solid var(--border);
  padding: 8px 16px; display: flex; flex-wrap: wrap; align-items: center; justify-content: space-between; gap: 10px;
}
.sim-toolbar-group { display: flex; align-items: center; gap: 6px; flex-wrap: wrap; }
.sim-body {
  flex: 1; min-height: 0; display: grid; grid-template-columns: minmax(0, 1fr) 365px;
}
.tracks-pane { padding: 14px 16px; overflow-y: auto; display: flex; flex-direction: column; gap: 12px; min-width: 0; min-height: 0; }
.inspector-pane {
  border-left: 1px solid var(--border); background: var(--surface);
  padding: 14px; overflow-y: auto; display: flex; flex-direction: column; gap: 12px; min-width: 0; min-height: 0;
}

.card {
  background: var(--surface); border: 1px solid var(--border); border-radius: var(--radius);
  box-shadow: var(--shadow); padding: 12px 14px; min-width: 0; overflow: hidden; flex-shrink: 0;
}
.card-hdr {
  display: flex; align-items: center; justify-content: space-between; margin-bottom: 8px; gap: 8px; flex-wrap: wrap;
}
.card-title { font-weight: 700; font-size: 13px; display: flex; align-items: center; gap: 6px; }
.card-sub { font-size: 11.5px; color: var(--text-muted); }

/* 严格防越界、防 HiDPI 滚雪球撑大的通用图表容器，随窗口高度自适应 */
.chart-scroll { width: 100%; overflow-y: auto; overflow-x: hidden; }
.chart-box { position: relative; width: 100%; overflow: hidden; }
.chart-box canvas { position: absolute; inset: 0; width: 100%; height: 100%; display: block; }
.track-card { padding: 10px 12px; flex-shrink: 0; }
.zoom-bar {
  display: flex; align-items: center; justify-content: space-between; gap: 10px; flex-wrap: wrap;
  background: var(--surface); border: 1px solid var(--border); border-radius: var(--radius);
  padding: 7px 12px; flex-shrink: 0; box-shadow: var(--shadow);
}
.zoom-group { display: flex; align-items: center; gap: 6px; }
.pan-wrap { flex: 1; min-width: 160px; display: flex; align-items: center; gap: 8px; }
.pan-slider { flex: 1; accent-color: var(--primary); cursor: pointer; }
.track-card canvas.grabbing { cursor: grabbing !important; }
.chart-scroll { scrollbar-gutter: stable; }
.track-tooltip {
  position: fixed; z-index: 999; pointer-events: none; display: none;
  background: var(--surface); color: var(--text); border: 1px solid var(--border-strong);
  border-radius: 8px; box-shadow: 0 8px 24px rgba(15,23,42,.18);
  padding: 8px 11px; font-size: 11.5px; line-height: 1.55; min-width: 215px; max-width: 300px;
}
.tt-hdr { font-weight: 700; color: var(--primary); border-bottom: 1px solid var(--border); padding-bottom: 3px; margin-bottom: 4px; font-family: var(--mono); }
.tt-row { display: flex; justify-content: space-between; gap: 10px; }
.tt-k { color: var(--text-muted); }
.tt-v { font-family: var(--mono); font-weight: 600; text-align: right; }
.track-sub-box { height: clamp(118px, 16vh, 180px); }
[data-density="compact"] .track-sub-box { height: clamp(92px, 12vh, 130px); }
[data-density="tall"] .track-sub-box { height: clamp(150px, 22vh, 240px); }
[data-density="compact"] .chart-scroll { max-height: min(40vh, 340px); }
[data-density="normal"] .chart-scroll { max-height: min(52vh, 520px); }
[data-density="tall"] .chart-scroll { max-height: min(68vh, 760px); }
.track-card canvas { cursor: crosshair; }

.legend-row { display: flex; align-items: center; gap: 10px; font-size: 11px; color: var(--text-muted); }
.lg-dot { display: inline-block; width: 8px; height: 8px; border-radius: 2px; margin-right: 4px; vertical-align: middle; }

table { width: 100%; border-collapse: collapse; font-size: 12px; }
th, td { padding: 5px 6px; text-align: left; border-bottom: 1px solid var(--border); }
th { color: var(--text-muted); font-weight: 600; font-size: 11px; text-transform: uppercase; }
tr.row-active { background: var(--primary-soft); }

.frame-grid { display: grid; grid-template-columns: repeat(4, 1fr); gap: 5px; margin-top: 6px; }
.frame-cell {
  border: 1px solid var(--border); border-radius: 6px; padding: 5px 6px; font-size: 11px;
  background: var(--surface-2); position: relative; overflow: hidden;
}
.frame-cell.used { border-color: var(--primary); background: var(--primary-soft); }
.frame-cell.dirty { border-color: var(--warn); }
.dirty-dot {
  position: absolute; top: 4px; right: 5px; width: 6px; height: 6px; border-radius: 50%; background: var(--warn);
}
.mem-kv-grid { display: grid; grid-template-columns: repeat(2, 1fr); gap: 6px; margin-top: 6px; font-size: 11.5px; }
.mem-kv { background: var(--surface-2); border-radius: 6px; padding: 5px 8px; display: flex; justify-content: space-between; }

.bar-track { height: 7px; background: var(--surface-2); border-radius: 99px; overflow: hidden; }
.bar-fill { height: 100%; background: var(--primary); border-radius: 99px; transition: width .2s; }

.console-box {
  font-family: var(--mono); font-size: 11.5px; background: var(--surface-2); border: 1px solid var(--border);
  border-radius: 8px; padding: 8px 10px; max-height: 150px; overflow-y: auto; white-space: pre-wrap; word-break: break-all;
}

.page-wrap { max-width: 1320px; margin: 0 auto; padding: 18px 20px; display: flex; flex-direction: column; gap: 16px; }
.grid-2 { display: grid; grid-template-columns: 1fr 1fr; gap: 16px; }
.grid-3 { display: grid; grid-template-columns: repeat(3, minmax(0, 1fr)); gap: 14px; }
.grid-4 { display: grid; grid-template-columns: repeat(4, minmax(0, 1fr)); gap: 12px; }
.split-accept { display: grid; grid-template-columns: 420px minmax(0, 1fr); gap: 16px; align-items: start; }

.kpi-card { padding: 14px; }
.kpi-label { font-size: 11.5px; color: var(--text-muted); font-weight: 600; }
.kpi-val { font-size: 23px; font-weight: 800; margin: 4px 0; }
.kpi-sub { font-size: 11.5px; color: var(--text-muted); }

.stack-bar { display: flex; height: 24px; border-radius: 7px; overflow: hidden; background: var(--surface-2); margin: 10px 0; }
.stack-seg { display: flex; align-items: center; justify-content: center; color: #fff; font-size: 11px; font-weight: 700; white-space: nowrap; overflow: hidden; }

.check-item {
  border: 1px solid var(--border); border-radius: 8px; padding: 8px 10px; margin-bottom: 8px;
  background: var(--surface); display: flex; flex-direction: column; gap: 4px;
}
.check-item.pass { border-left: 3px solid var(--ok); }
.check-item.fail { border-left: 3px solid var(--err); background: var(--err-soft); }
.check-top { display: flex; align-items: center; justify-content: space-between; gap: 8px; font-weight: 600; }

.hint-card { border-radius: 8px; padding: 9px 11px; border: 1px solid var(--border); margin-bottom: 8px; }
.hint-card.warn { background: var(--warn-soft); border-color: var(--warn); }
.hint-card.error, .hint-card.err { background: var(--err-soft); border-color: var(--err); }
.hint-card.ok { background: var(--ok-soft); border-color: var(--ok); }
.hint-card.info { background: var(--primary-soft); border-color: var(--primary); }
.hint-title { font-weight: 700; font-size: 12.5px; margin-bottom: 2px; }

.statusbar {
  height: 28px; background: var(--surface); border-top: 1px solid var(--border);
  padding: 0 16px; display: flex; align-items: center; justify-content: space-between;
  font-size: 11.5px; color: var(--text-muted);
}

.delta-good { color: var(--ok); font-weight: 700; }
.delta-bad { color: var(--err); font-weight: 700; }

@media (max-width: 1080px) {
  .sim-body, .split-accept, .grid-2, .grid-3, .grid-4 { grid-template-columns: 1fr; height: auto; }
  .inspector-pane { border-left: none; border-top: 1px solid var(--border); }
}
@media print {
  .topbar, .statusbar, .no-print { display: none !important; }
  .view { display: none !important; height: auto !important; overflow: visible !important; }
  #view-report { display: block !important; }
  .card { box-shadow: none; break-inside: avoid; }
}
</style>
</head>
<body>

<header class="topbar">
  <div class="brand">
    <div class="brand-icon">OS</div>
    <span class="brand-title">MiniOS Studio · 专业剖析工作台</span>
    <span id="badge-member" class="tag">读取成员中...</span>
    <button id="btn-reset-owner" class="btn-pill-warn" style="display:none" title="同步本机属主记录">↺ 重置属主</button>
    <span id="badge-exe" class="tag">检测可执行文件...</span>
  </div>

  <nav class="tabs" role="tablist">
    <button class="tab-btn active" data-tab="sim">1. 仿真调试</button>
    <button class="tab-btn" data-tab="probe">2. 硬件探测</button>
    <button class="tab-btn" data-tab="accept">3. 一键自检</button>
    <button class="tab-btn" data-tab="report">4. 诊断报告</button>
  </nav>

  <div class="top-actions">
    <button class="btn sm" id="btn-refresh-all" title="重新检测编译状态、成员配置与日志文件">↻ 刷新状态</button>
    <button class="btn ok sm" id="btn-global-accept">▶ Run W1~W4</button>
    <button class="btn sm" id="btn-theme" title="切换浅色 / 深色主题">☀ / ☾</button>
  </div>
</header>

<!-- ==================== 1. 仿真调试 ==================== -->
<section id="view-sim" class="view active">
  <div class="sim-toolbar">
    <div class="sim-toolbar-group">
      <select id="sel-workload"></select>
      <button class="btn primary sm" id="btn-sim-start">启动 / 重置</button>
      <button class="btn sm" id="btn-step-1" disabled>单步 +1</button>
      <button class="btn sm" id="btn-step-5" disabled>步进 +5</button>
      <button class="btn sm" id="btn-play" disabled>▶ 自动播放</button>
      <select id="sel-speed" title="自动播放速度">
        <option value="450">1x</option>
        <option value="180" selected>2x</option>
        <option value="60">5x</option>
      </select>
      <select id="sel-density" title="轨道纵向高度模式">
        <option value="compact">高度: 紧凑</option>
        <option value="normal" selected>高度: 标准</option>
        <option value="tall">高度: 宽大</option>
      </select>
      <button class="btn sm" id="btn-run-end" disabled>运行到底</button>
      <button class="btn sm" id="btn-check-dl" disabled>死锁检测</button>
    </div>
    <div class="sim-toolbar-group">
      <span class="tag primary num" id="sim-tick-pill">Tick 0 · 待启动</span>
      <input type="text" id="inp-note" placeholder="写入调试笔记 (note)..." style="width:185px">
      <button class="btn sm" id="btn-send-note" disabled>记录</button>
    </div>
  </div>

  <div class="sim-body">
    <div class="tracks-pane">
      <div class="zoom-bar">
        <div class="zoom-group">
          <span class="card-sub" style="font-weight:700;color:var(--text)" title="绘图区内：滚轮缩放、左键拖拽平移、单击定位；左侧标签区/边缘：滚轮上下翻页">横轴视图</span>
          <button class="btn sm" id="btn-zoom-out" title="缩小横轴 (显示更长时段)">－ 缩小</button>
          <button class="btn sm" id="btn-zoom-in" title="放大横轴 (查看细节色块)">＋ 放大</button>
          <button class="btn sm" id="btn-zoom-reset" title="重置为完整时间轴">适配全景</button>
        </div>
        <div class="pan-wrap">
          <span class="card-sub">平移</span>
          <input type="range" class="pan-slider" id="rng-pan" min="0" max="1000" value="0" disabled title="拖动平移横轴视窗">
        </div>
        <span class="tag num" id="zoom-info">1.0x · 全景</span>
      </div>
      <div class="card track-card">
        <div class="card-hdr">
          <div class="card-title">CPU Scheduling Track <span class="card-sub">真实物理时钟甘特图（点击任意 Tick 回溯快照）</span></div>
          <div class="legend-row">
            <span><i class="lg-dot" style="background:var(--primary)"></i>RUNNING</span>
            <span><i class="lg-dot" style="background:var(--warn)"></i>BLOCKED</span>
            <span class="num" id="track-cpu-meta">待启动</span>
          </div>
        </div>
        <div class="chart-scroll">
          <div class="chart-box" id="box-cpu" style="height:156px"><canvas id="cv-cpu"></canvas></div>
        </div>
      </div>

      <div class="card track-card">
        <div class="card-hdr">
          <div class="card-title">Page Fault &amp; Swap Track <span class="card-sub">镜像双向柱图（上: 缺页 PF / 下: 换页 Swap）</span></div>
          <span class="card-sub num" id="track-mem-meta">PF=0 | Out=0 | In=0</span>
        </div>
        <div class="chart-box track-sub-box"><canvas id="cv-mem"></canvas></div>
      </div>

      <div class="card track-card">
        <div class="card-hdr">
          <div class="card-title">Disk Seek &amp; SSD GC Track <span class="card-sub">镜像双向柱图（上: 寻道增量 / 下: GC 与热节流）</span></div>
          <span class="card-sub num" id="track-disk-meta">Seek=0 | GC=0 | Thermal=0</span>
        </div>
        <div class="chart-box track-sub-box"><canvas id="cv-disk"></canvas></div>
      </div>

      <div class="card track-card">
        <div class="card-hdr">
          <div class="card-title">Mem Stall &amp; APIC IRQ Track <span class="card-sub">镜像双向柱图（上: 访存停顿 / 下: 中断周期）</span></div>
          <span class="card-sub num" id="track-irq-meta">MemStall=0 | IRQ=0</span>
        </div>
        <div class="chart-box track-sub-box"><canvas id="cv-irq"></canvas></div>
      </div>

      <div class="card">
        <div class="card-hdr">
          <div class="card-title">实时内核控制台日志</div>
          <span class="card-sub">零侵入管道交互输出</span>
        </div>
        <div class="console-box" id="sim-console">点击上方“启动 / 重置”即可启动 minios.exe 交互式仿真会话。</div>
      </div>
    </div>

    <aside class="inspector-pane">
      <div class="card-hdr" style="margin-bottom:0">
        <div class="card-title">Snapshot Inspector</div>
        <span class="tag primary num" id="insp-tick">Tick -</span>
      </div>

      <div class="card" style="padding:10px 12px">
        <div class="card-hdr"><span class="card-title">Process Table</span><span class="card-sub num" id="insp-proc-cnt">0 进程</span></div>
        <div style="max-height:200px;overflow-y:auto">
          <table>
            <thead><tr><th>PID</th><th>Name</th><th>State</th><th>Lvl</th><th>PC</th></tr></thead>
            <tbody id="insp-proc-body"><tr><td colspan="5" style="color:var(--text-muted)">暂无数据</td></tr></tbody>
          </table>
        </div>
      </div>

      <div class="card" style="padding:10px 12px">
        <div class="card-hdr"><span class="card-title">Memory Frames &amp; TLB</span><span class="card-sub num" id="insp-mem-meta">0/0</span></div>
        <div id="insp-mem-body"></div>
      </div>

      <div class="card" style="padding:10px 12px">
        <div class="card-hdr"><span class="card-title">Disks &amp; Devices</span><span class="card-sub num" id="insp-lock-meta">Locks: 0</span></div>
        <div id="insp-disk-list" style="display:flex;flex-direction:column;gap:8px;font-size:12px"></div>
        <div id="insp-dev-list" style="margin-top:8px;font-size:11.5px;color:var(--text-muted)"></div>
      </div>

      <div class="card" style="padding:10px 12px">
        <div class="card-hdr"><span class="card-title">Bottleneck Diagnostics</span></div>
        <div id="insp-hints" style="font-size:12px;color:var(--text-muted)">运行仿真或自检后自动生成瓶颈归因提示。</div>
      </div>
    </aside>
  </div>
</section>

<!-- ==================== 2. 硬件探测 ==================== -->
<section id="view-probe" class="view">
  <div class="page-wrap">
    <div class="card">
      <div class="card-hdr" style="margin-bottom:0">
        <div>
          <div class="card-title">硬件黑盒微基准探测实验室 (probe/hw_probe_demo.cpp)</div>
          <div class="card-sub">一键编译并运行探测程序，自动解析工作集延迟、异构磁盘寻道与 APIC 中断合并对比图表。</div>
        </div>
        <button class="btn primary" id="btn-run-probe">▶ 编译并运行硬件探测</button>
      </div>
    </div>

    <div class="grid-3">
      <div class="card">
        <div class="card-hdr"><div class="card-title">工作集大小 vs 访存平均周期</div><span class="card-sub">TLB 容量拐点</span></div>
        <div class="chart-box" style="height:215px"><canvas id="cv-probe-ws"></canvas></div>
      </div>
      <div class="card">
        <div class="card-hdr"><div class="card-title">Disk 0 (HDD) vs Disk 1 (SSD)</div><span class="card-sub">单次 I/O 周期</span></div>
        <div class="chart-box" style="height:215px"><canvas id="cv-probe-disk"></canvas></div>
      </div>
      <div class="card">
        <div class="card-hdr"><div class="card-title">APIC 中断合并窗口开销</div><span class="card-sub">20 次连续 I/O</span></div>
        <div class="chart-box" style="height:215px"><canvas id="cv-probe-irq"></canvas></div>
      </div>
    </div>

    <div class="card">
      <div class="card-hdr"><div class="card-title">探测程序原始输出</div><span class="card-sub" id="probe-status">尚未运行</span></div>
      <div class="console-box" id="probe-console" style="max-height:280px">点击上方“编译并运行硬件探测”查看探测详情。</div>
    </div>
  </div>
</section>

<!-- ==================== 3. 一键自检 ==================== -->
<section id="view-accept" class="view">
  <div class="page-wrap">
    <div class="grid-4">
      <div class="card kpi-card">
        <div class="kpi-label">W1~W3 基础功能得分</div>
        <div class="kpi-val num" id="kpi-func">-- / 60</div>
        <div class="kpi-sub" id="kpi-func-sub">点击右上角 Run W1~W4 开始自检</div>
      </div>
      <div class="card kpi-card">
        <div class="kpi-label">W4 公开负载参考效能分</div>
        <div class="kpi-val num" id="kpi-w4-score">-- / 100</div>
        <div class="kpi-sub" id="kpi-w4-grade">综合提速比 p_W4: --</div>
      </div>
      <div class="card kpi-card">
        <div class="kpi-label">W4 总周期 T / 平均周转 R</div>
        <div class="kpi-val num" id="kpi-w4-tr">-- / --</div>
        <div class="kpi-sub" id="kpi-w4-tr-sub">基准: 624 / 188.50</div>
      </div>
      <div class="card kpi-card">
        <div class="kpi-label">最大带权周转 W &amp; 泄漏状态</div>
        <div class="kpi-val num" id="kpi-w4-w">--</div>
        <div class="kpi-sub" id="kpi-w4-leak">基准: 45.33 | Leaks: --</div>
      </div>
    </div>

    <div class="split-accept">
      <div class="card">
        <div class="card-hdr">
          <div class="card-title">基础功能校验清单 (W1~W3 · 60分)</div>
          <span class="tag" id="accept-pass-badge">待运行</span>
        </div>
        <div id="accept-check-list" style="color:var(--text-muted)">尚未执行自检。</div>
      </div>

      <div style="display:flex;flex-direction:column;gap:14px">
        <div class="card">
          <div class="card-hdr">
            <div class="card-title">W4 物理时钟周期构成剖析</div>
            <span class="card-sub num" id="accept-tot-cyc">Total: --</span>
          </div>
          <div class="stack-bar" id="accept-stack-bar"></div>
          <div class="grid-4" id="accept-hw-strip" style="margin-top:10px"></div>
        </div>

        <div class="card">
          <div class="card-hdr"><div class="card-title">自动化瓶颈归因与自查提示</div></div>
          <div id="accept-hints">运行自检后将在此给出基于物理周期构成的优化方向提示。</div>
        </div>

        <div class="card">
          <div class="card-hdr"><div class="card-title">W4 原始评测输出</div></div>
          <div class="console-box" id="accept-raw-w4">尚未运行。</div>
        </div>
      </div>
    </div>
  </div>
</section>

<!-- ==================== 4. 诊断报告 ==================== -->
<section id="view-report" class="view">
  <div class="page-wrap">
    <div class="card">
      <div class="card-hdr" style="margin-bottom:0">
        <div>
          <div class="card-title">优化演进历程与版本对比诊断报告</div>
          <div class="card-sub" id="report-meta">只读解析本地 log/ 历史遥测与本次会话记录，支持导出图表与打印 PDF 报告。</div>
        </div>
        <div class="sim-toolbar-group no-print">
          <button class="btn sm" id="btn-refresh-hist">刷新日志</button>
          <button class="btn sm" id="btn-export-png">导出趋势图 PNG</button>
          <button class="btn primary sm" id="btn-print-report">打印 / 导出 PDF</button>
        </div>
      </div>
    </div>

    <div class="card">
      <div class="card-hdr">
        <div class="card-title">W4 历史优化趋势曲线 (双 Y 轴：左轴总周期 T / 右轴参考效能分)</div>
        <span class="card-sub num" id="hist-summary">读取中...</span>
      </div>
      <div class="chart-box" style="height:245px"><canvas id="cv-hist-trend"></canvas></div>
    </div>

    <div class="card">
      <div class="card-hdr">
        <div class="card-title">双版本指标 Diff 对照表（消融实验对比）</div>
        <div class="sim-toolbar-group no-print">
          <span class="card-sub">基准 A:</span>
          <select id="sel-diff-a"></select>
          <span class="card-sub">对比 B:</span>
          <select id="sel-diff-b"></select>
        </div>
      </div>
      <table>
        <thead>
          <tr><th>核心指标</th><th>版本 A (基准)</th><th>版本 B (当前)</th><th>净变化 (B - A)</th><th>改善评价</th></tr>
        </thead>
        <tbody id="diff-table-body">
          <tr><td colspan="5" style="color:var(--text-muted)">请先运行至少一次“一键自检 (Run W1~W4)”以生成详细指标对比。</td></tr>
        </tbody>
      </table>
    </div>
  </div>
</section>

<footer class="statusbar">
  <div id="status-left">MiniOS Studio 就绪 · 零侵入模式（不修改 C++ 源码与防篡改哈希）</div>
  <div class="num" id="status-right">Python Stdlib HTTP Bridge · 127.0.0.1</div>
</footer>
<div id="track-tooltip" class="track-tooltip"></div>

<script>
const STATE = {
  info: null,
  snapshots: [],
  selectedIdx: -1,
  playing: false,
  playTimer: null,
  stepping: false,
  finished: false,
  lastAccept: null,
  history: null,
  lastProbe: null,
  viewMinT: null,
  viewMaxT: null,
  hoverTick: null,
};

const PID_COLORS = ['#4f46e5','#10b981','#06b6d4','#ec4899','#8b5cf6','#f97316','#14b8a6','#3b82f6'];
const pidColor = pid => PID_COLORS[Math.abs(pid) % PID_COLORS.length];

async function api(path, body = null) {
  const opt = body === null ? { method: 'GET' } : {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(body),
  };
  const res = await fetch(path, opt);
  return await res.json();
}

function setStatus(msg) {
  document.getElementById('status-left').textContent = msg;
}

/* ==================== 主题与标签切换 ==================== */
const savedTheme = localStorage.getItem('minios_theme') || 'light';
document.documentElement.setAttribute('data-theme', savedTheme);
document.getElementById('btn-theme').onclick = () => {
  const cur = document.documentElement.getAttribute('data-theme');
  const nxt = cur === 'dark' ? 'light' : 'dark';
  document.documentElement.setAttribute('data-theme', nxt);
  localStorage.setItem('minios_theme', nxt);
  redrawAllCharts();
};

document.querySelectorAll('.tab-btn').forEach(btn => {
  btn.onclick = () => {
    document.querySelectorAll('.tab-btn').forEach(b => b.classList.remove('active'));
    document.querySelectorAll('.view').forEach(v => v.classList.remove('active'));
    btn.classList.add('active');
    document.getElementById('view-' + btn.dataset.tab).classList.add('active');
    if (btn.dataset.tab === 'report') loadHistory();
    requestAnimationFrame(redrawAllCharts);
  };
});

/* ==================== 状态自动检测与手动刷新 ==================== */
async function refreshInfo(manual = false) {
  try {
    const prev = STATE.info;
    const info = await api('/api/info');
    if (!info || !info.ok) return;
    STATE.info = info;

    const mb = document.getElementById('badge-member');
    mb.textContent = `${info.member.id} ${info.member.name} (${info.member.role})`;
    const ownerMismatch = !!(info.owner && info.owner.mismatch);
    mb.className = 'tag ' + (ownerMismatch ? 'warn' : (info.member.configured ? 'ok' : 'warn'));
    const btnOwner = document.getElementById('btn-reset-owner');
    if (btnOwner) {
      if (ownerMismatch) {
        btnOwner.style.display = 'inline-flex';
        const tip = `本机历史属主记录为 ${info.owner.saved_id} ${info.owner.saved_name || ''}，与当前 MemberConfig.h (${info.member.id} ${info.member.name}) 不一致。点击一键同步为当前身份（更新 ~/.minios_owner）。`;
        btnOwner.title = tip;
        mb.title = tip;
      } else {
        btnOwner.style.display = 'none';
        mb.title = '当前工程成员身份（与本机属主记录一致）';
      }
    }

    const eb = document.getElementById('badge-exe');
    if (!info.exe_exists) {
      eb.textContent = '未编译 minios.exe';
      eb.className = 'tag err';
    } else if (info.src_dirty) {
      eb.textContent = `源码已改·待重编 (${info.exe_mtime_str})`;
      eb.className = 'tag warn';
    } else {
      eb.textContent = `minios 已就绪 (${info.exe_mtime_str})`;
      eb.className = 'tag ok';
    }

    const sel = document.getElementById('sel-workload');
    const prevWl = sel.value;
    const newHtml = info.workloads.map(w => `<option value="${w.id}">${w.label}</option>`).join('');
    if (sel.innerHTML !== newHtml) {
      sel.innerHTML = newHtml;
      if (prevWl && info.workloads.some(w => w.id === prevWl)) sel.value = prevWl;
    }

    if (manual) {
      await loadHistory();
      setStatus(`状态已手动刷新 · ${eb.textContent}`);
    } else if (prev && (!prev.exe_exists && info.exe_exists)) {
      setStatus(`✅ 检测到已编译生成 minios.exe (${info.exe_mtime_str})，状态已自动更新`);
    } else if (prev && prev.exe_exists && info.exe_exists && info.exe_mtime > prev.exe_mtime + 0.5) {
      setStatus(`✅ 检测到新的编译产物 (${info.exe_mtime_str})，可直接重新运行仿真或自检`);
    }
  } catch (e) {
    if (manual) setStatus('刷新失败：请确认后台 Python 服务仍在运行');
  }
}

document.getElementById('btn-refresh-all').onclick = () => refreshInfo(true);
document.getElementById('btn-reset-owner').onclick = async () => {
  const btn = document.getElementById('btn-reset-owner');
  btn.disabled = true;
  try {
    const res = await api('/api/owner/reset', {});
    if (res && res.ok) {
      await refreshInfo(false);
      setStatus(`✅ ${res.msg}`);
    } else {
      setStatus(`⚠️ ${(res && res.error) || '重置本机属主记录失败'}`);
    }
  } finally {
    btn.disabled = false;
  }
};
window.addEventListener('focus', () => refreshInfo(false));
document.addEventListener('visibilitychange', () => { if (!document.hidden) refreshInfo(false); });

async function initApp() {
  await refreshInfo(false);
  await loadHistory();
  setInterval(() => { if (!document.hidden) refreshInfo(false); }, 3000);
}

/* ==================== 仿真控制 ==================== */
function setSimButtons(active) {
  ['btn-step-1','btn-step-5','btn-play','btn-run-end','btn-check-dl','btn-send-note'].forEach(id => {
    document.getElementById(id).disabled = !active;
  });
}

function stopPlay() {
  STATE.playing = false;
  if (STATE.playTimer) { clearTimeout(STATE.playTimer); STATE.playTimer = null; }
  document.getElementById('btn-play').textContent = '▶ 自动播放';
}

document.getElementById('btn-sim-start').onclick = async () => {
  stopPlay();
  const wl = document.getElementById('sel-workload').value;
  setStatus(`正在启动 ${wl} 交互仿真...`);
  const res = await api('/api/sim/start', { workload: wl });
  if (!res.ok) { alert(res.error); setStatus(res.error); return; }
  STATE.snapshots = res.snapshots || [];
  STATE.finished = !!res.finished;
  STATE.selectedIdx = STATE.snapshots.length - 1;
  STATE.viewMinT = null;
  STATE.viewMaxT = null;
  setSimButtons(!STATE.finished);
  updateSimUI(res.console);
  setStatus(`已启动 ${res.workload_label} · Tick 0`);
};

async function doStep(n) {
  if (STATE.stepping || STATE.finished) return false;
  STATE.stepping = true;
  try {
    const res = await api('/api/sim/step', { n });
    if (!res.ok) {
      stopPlay();
      STATE.finished = true;
      setSimButtons(false);
      setStatus(res.error || '仿真已结束');
      return false;
    }
    STATE.snapshots = res.snapshots || STATE.snapshots;
    STATE.finished = !!res.finished;
    STATE.selectedIdx = STATE.snapshots.length - 1;
    if (STATE.finished) {
      stopPlay();
      setSimButtons(false);
      const finalT = STATE.snapshots.length ? STATE.snapshots[STATE.snapshots.length - 1].tick : 0;
      setStatus(`✅ 仿真已完成并自动停机（总周期 Tick=${finalT}）`);
    }
    updateSimUI(res.console);
    return !STATE.finished;
  } finally {
    STATE.stepping = false;
  }
}

document.getElementById('btn-step-1').onclick = () => doStep(1);
document.getElementById('btn-step-5').onclick = () => doStep(5);

document.getElementById('btn-play').onclick = () => {
  if (STATE.playing) { stopPlay(); return; }
  if (STATE.finished) return;
  STATE.playing = true;
  document.getElementById('btn-play').textContent = '⏸ 暂停';
  const loop = async () => {
    if (!STATE.playing || STATE.finished) { stopPlay(); return; }
    const cont = await doStep(1);
    if (cont && STATE.playing && !STATE.finished) {
      const delay = parseInt(document.getElementById('sel-speed').value, 10) || 180;
      STATE.playTimer = setTimeout(loop, delay);
    } else {
      stopPlay();
    }
  };
  loop();
};

document.getElementById('btn-run-end').onclick = async () => {
  stopPlay();
  setStatus('正在运行至仿真结束...');
  const res = await api('/api/sim/run', {});
  if (!res.ok) { alert(res.error); return; }
  STATE.snapshots = res.snapshots || STATE.snapshots;
  STATE.finished = true;
  STATE.selectedIdx = STATE.snapshots.length - 1;
  setSimButtons(false);
  updateSimUI(res.console);
  const finalT = STATE.snapshots.length ? STATE.snapshots[STATE.snapshots.length - 1].tick : 0;
  setStatus(`✅ 仿真已运行至结束（总周期 Tick=${finalT}）`);
};

document.getElementById('btn-check-dl').onclick = async () => {
  const res = await api('/api/sim/check_dl', {});
  if (!res.ok) { alert(res.error); return; }
  updateConsole(res.console);
  setStatus(res.detected ? '⚠️ 检测到死锁环路！' : '✅ 当前无死锁环路');
};

document.getElementById('btn-send-note').onclick = async () => {
  const inp = document.getElementById('inp-note');
  const msg = inp.value.trim();
  if (!msg) return;
  const res = await api('/api/sim/note', { msg });
  if (!res.ok) { alert(res.error); return; }
  inp.value = '';
  updateConsole(res.console);
  setStatus('调试笔记已写入 MiniOS 遥测日志');
};

function updateConsole(lines) {
  if (!lines) return;
  const box = document.getElementById('sim-console');
  box.textContent = lines.join('\n');
  box.scrollTop = box.scrollHeight;
}

function updateSimUI(consoleLines) {
  if (consoleLines) updateConsole(consoleLines);
  const snaps = STATE.snapshots;
  if (!snaps.length) return;
  const idx = Math.max(0, Math.min(STATE.selectedIdx, snaps.length - 1));
  const s = snaps[idx];
  const pill = document.getElementById('sim-tick-pill');
  pill.textContent = `Tick ${s.tick} · ${snaps.length} 采样${STATE.finished ? ' · 已停机' : ''}`;
  pill.className = 'tag num ' + (STATE.finished ? 'ok' : 'primary');
  renderInspector(s);
  drawSimTracks();
}

function renderInspector(s) {
  document.getElementById('insp-tick').textContent = `Tick ${s.tick}`;
  document.getElementById('insp-proc-cnt').textContent = `${s.procs.length} 进程${s.cpu_policy ? ' · ' + s.cpu_policy : ''}`;

  const tbody = document.getElementById('insp-proc-body');
  if (!s.procs.length) {
    tbody.innerHTML = '<tr><td colspan="5" style="color:var(--text-muted)">无进程记录</td></tr>';
  } else {
    tbody.innerHTML = s.procs.map(p => {
      const cls = p.state === 'RUNNING' ? 'row-active' : '';
      const badgeCls = p.state === 'RUNNING' ? 'ok' : (p.state.includes('BLOCK') ? 'warn' : (p.state === 'TERMINATED' ? '' : 'primary'));
      const pcTxt = p.code_len > 0 ? `${p.pc}/${p.code_len}` : `${p.pc}`;
      return `<tr class="${cls}">
        <td class="num"><b style="color:${pidColor(p.pid)}">${p.pid}</b></td>
        <td>${p.name}</td>
        <td><span class="tag ${badgeCls}">${p.state}</span></td>
        <td class="num">Q${p.lvl}</td>
        <td class="num">${pcTxt}</td>
      </tr>`;
    }).join('');
  }

  // Memory Frames (兼容详细页框网格与汇总模式)
  const mem = s.mem;
  const totalF = mem.total || 0;
  document.getElementById('insp-mem-meta').textContent = `${mem.used}/${totalF} 帧 · DRAM冲突 ${s.metrics.dram_conf}`;
  const mbody = document.getElementById('insp-mem-body');
  if (mem.frames && mem.frames.length) {
    mbody.innerHTML = `<div class="frame-grid">` + mem.frames.map(f => {
      const used = f.pid >= 0;
      const style = used ? `border-color:${pidColor(f.pid)}` : '';
      return `<div class="frame-cell ${used ? 'used' : ''} ${f.dirty ? 'dirty' : ''}" style="${style}" title="Frame ${f.idx} PID=${f.pid} Page=${f.page} R=${f.ref} D=${f.dirty}">
        ${f.dirty ? '<span class="dirty-dot" title="Dirty"></span>' : ''}
        <div class="num" style="font-weight:700">F${f.idx}</div>
        <div class="num" style="color:var(--text-muted)">${used ? `P${f.pid}:p${f.page}` : 'FREE'}</div>
      </div>`;
    }).join('') + `</div>`;
  } else {
    const pct = totalF > 0 ? Math.round(100 * mem.used / totalF) : 0;
    mbody.innerHTML = `
      <div class="bar-track" style="margin-top:4px"><div class="bar-fill" style="width:${pct}%"></div></div>
      <div class="mem-kv-grid num">
        <div class="mem-kv"><span>TLB 缺失</span><b>${s.metrics.tlb_miss.toFixed(1)}%</b></div>
        <div class="mem-kv"><span>缺页 PF</span><b>${s.metrics.pf}/${s.metrics.mem_acc} (${s.metrics.fault_rate.toFixed(1)}%)</b></div>
        <div class="mem-kv"><span>换出 Out</span><b>${s.metrics.swap_out}</b></div>
        <div class="mem-kv"><span>换入 In</span><b>${s.metrics.swap_in}</b></div>
      </div>`;
  }

  // Disks & Devices
  document.getElementById('insp-lock-meta').textContent = `Locks: ${s.devs.held_locks}`;
  const dlist = document.getElementById('insp-disk-list');
  dlist.innerHTML = (s.disks || []).map(d => {
    const usedPct = d.total_blks ? Math.round(100 * (d.total_blks - d.free_blks) / d.total_blks) : 0;
    return `<div>
      <div style="display:flex;justify-content:space-between" class="num">
        <b>DISK#${d.disk_id} ${d.disk_id === 1 ? '(SSD)' : '(HDD)'}</b>
        <span>Head=${d.head} · Q=${d.queue} · Seek=${d.total_seek}</span>
      </div>
      <div class="bar-track" style="margin-top:3px"><div class="bar-fill" style="width:${usedPct}%"></div></div>
    </div>`;
  }).join('') || '<span style="color:var(--text-muted)">无磁盘快照</span>';

  const devEl = document.getElementById('insp-dev-list');
  devEl.innerHTML = (s.devs.devices || []).map(dv =>
    `<div class="num">${dv.name}: ${dv.status || ('PID=' + dv.active_pid)} (buf=${dv.spool}, wait=${dv.wait})</div>`
  ).join('');

  const hEl = document.getElementById('insp-hints');
  hEl.innerHTML = (s.hints || []).map(h =>
    `<div class="hint-card ${h.level}"><div class="hint-title">${h.title}</div><div>${h.detail}</div></div>`
  ).join('');
}

/* ==================== 严格防越界 HiDPI Canvas 引擎 ==================== */
function setupCanvas(id) {
  const cv = document.getElementById(id);
  if (!cv || !cv.parentElement) return null;
  const w = cv.parentElement.clientWidth;
  const h = cv.parentElement.clientHeight;
  if (w < 20 || h < 20) return null;
  const dpr = Math.min(2.5, window.devicePixelRatio || 1);
  const pw = Math.max(1, Math.floor(w * dpr));
  const ph = Math.max(1, Math.floor(h * dpr));
  if (cv.width !== pw || cv.height !== ph) {
    cv.width = pw;
    cv.height = ph;
  }
  const ctx = cv.getContext('2d');
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  ctx.clearRect(0, 0, w, h);
  const cs = getComputedStyle(document.documentElement);
  return {
    cv, ctx, w, h,
    text: cs.getPropertyValue('--text').trim(),
    muted: cs.getPropertyValue('--text-muted').trim(),
    border: cs.getPropertyValue('--border').trim(),
    surface2: cs.getPropertyValue('--surface-2').trim(),
    primary: cs.getPropertyValue('--primary').trim(),
    ok: cs.getPropertyValue('--ok').trim(),
    warn: cs.getPropertyValue('--warn').trim(),
    err: cs.getPropertyValue('--err').trim(),
    cyan: cs.getPropertyValue('--cyan').trim(),
  };
}

const TRACK_PAD_L = 84;
const TRACK_PAD_R = 14; // 恢复完整右侧空间；非坐标轴区域（左侧标签区与右侧边缘）支持滚轮上下翻页

function drawHoverLine(g, padL, padR, padT, padB, minT, maxT) {
  if (STATE.hoverTick === null) return;
  if (STATE.hoverTick < minT || STATE.hoverTick > maxT) return;
  const plotW = g.w - padL - padR;
  const span = Math.max(1, maxT - minT);
  const x = padL + ((STATE.hoverTick - minT) / span) * plotW;
  g.ctx.save();
  g.ctx.strokeStyle = g.muted;
  g.ctx.setLineDash([3, 3]);
  g.ctx.lineWidth = 1;
  g.ctx.beginPath(); g.ctx.moveTo(x, padT); g.ctx.lineTo(x, g.h - padB); g.ctx.stroke();
  g.ctx.restore();
}

function drawXAxisTicks(g, padL, padR, axisY, minT, maxT) {
  const { ctx, w } = g;
  const plotW = w - padL - padR;
  const span = Math.max(1, maxT - minT);
  const maxLabels = Math.max(2, Math.floor(plotW / 72));
  const rawStep = span / maxLabels;
  const niceSteps = [1, 2, 5, 10, 20, 25, 50, 100, 200, 500];
  let step = niceSteps[niceSteps.length - 1];
  for (const s of niceSteps) { if (s >= rawStep) { step = s; break; } }

  ctx.fillStyle = g.muted;
  ctx.font = '10px monospace';
  ctx.textAlign = 'center';
  const start = Math.ceil(minT / step) * step;
  for (let t = start; t <= maxT; t += step) {
    const x = padL + ((t - minT) / span) * plotW;
    if (x < padL + 12 || x > w - padR - 12) continue;
    ctx.strokeStyle = g.border;
    ctx.beginPath(); ctx.moveTo(x, axisY); ctx.lineTo(x, axisY + 4); ctx.stroke();
    ctx.fillText(String(t), x, axisY + 14);
  }
  ctx.textAlign = 'left';
}

function getGlobalTickBounds() {
  const snaps = STATE.snapshots;
  if (!snaps.length) return { gMin: 0, gMax: 1 };
  const gMin = snaps[0].tick;
  const gMax = Math.max(gMin + 1, snaps[snaps.length - 1].tick);
  return { gMin, gMax };
}

function getViewportBounds() {
  const { gMin, gMax } = getGlobalTickBounds();
  const gSpan = Math.max(1, gMax - gMin);
  if (STATE.viewMinT === null || STATE.viewMaxT === null) {
    return { minT: gMin, maxT: gMax, gMin, gMax, zoom: 1.0 };
  }
  let vSpan = Math.max(Math.min(10, gSpan), Math.min(gSpan, STATE.viewMaxT - STATE.viewMinT));
  let vMin = Math.max(gMin, Math.min(gMax - vSpan, STATE.viewMinT));
  let vMax = vMin + vSpan;
  if (vSpan >= gSpan - 0.01) {
    STATE.viewMinT = null;
    STATE.viewMaxT = null;
    return { minT: gMin, maxT: gMax, gMin, gMax, zoom: 1.0 };
  }
  STATE.viewMinT = vMin;
  STATE.viewMaxT = vMax;
  return { minT: vMin, maxT: vMax, gMin, gMax, zoom: gSpan / vSpan };
}

function updateZoomControls() {
  const { minT, maxT, gMin, gMax, zoom } = getViewportBounds();
  const gSpan = Math.max(1, gMax - gMin);
  const vSpan = Math.max(1, maxT - minT);
  const infoEl = document.getElementById('zoom-info');
  const rng = document.getElementById('rng-pan');
  if (!STATE.snapshots.length) {
    infoEl.textContent = '1.0x · 全景';
    rng.disabled = true; rng.value = 0;
    return;
  }
  infoEl.textContent = `${zoom.toFixed(1)}x · Tick ${Math.round(minT)}~${Math.round(maxT)} / ${gMax}`;
  if (zoom <= 1.01) {
    rng.disabled = true;
    rng.value = 0;
  } else {
    rng.disabled = false;
    const maxOffset = Math.max(0.001, gSpan - vSpan);
    rng.value = String(Math.round(((minT - gMin) / maxOffset) * 1000));
  }
}

function applyZoom(factor, anchorRatio = 0.5) {
  if (!STATE.snapshots.length) return;
  const { minT, maxT, gMin, gMax } = getViewportBounds();
  const gSpan = Math.max(1, gMax - gMin);
  const minAllowedSpan = Math.min(gSpan, 10);
  const curSpan = maxT - minT;
  const newSpan = Math.max(minAllowedSpan, Math.min(gSpan, curSpan * factor));
  if (newSpan >= gSpan - 0.01) {
    STATE.viewMinT = null;
    STATE.viewMaxT = null;
  } else {
    const anchorT = minT + anchorRatio * curSpan;
    let nMin = anchorT - anchorRatio * newSpan;
    nMin = Math.max(gMin, Math.min(gMax - newSpan, nMin));
    STATE.viewMinT = nMin;
    STATE.viewMaxT = nMin + newSpan;
  }
  drawSimTracks();
}

function panByDeltaTicks(dt) {
  if (!STATE.snapshots.length || STATE.viewMinT === null) return;
  const { minT, maxT, gMin, gMax } = getViewportBounds();
  const vSpan = maxT - minT;
  let nMin = Math.max(gMin, Math.min(gMax - vSpan, minT + dt));
  STATE.viewMinT = nMin;
  STATE.viewMaxT = nMin + vSpan;
  drawSimTracks();
}

function drawPlayheadTick(g, padL, padR, padT, padB, minT, maxT) {
  if (STATE.selectedIdx < 0 || !STATE.snapshots.length) return;
  const selTick = STATE.snapshots[STATE.selectedIdx].tick;
  if (selTick < minT - 0.5 || selTick > maxT + 0.5) return;
  const plotW = g.w - padL - padR;
  const span = Math.max(1, maxT - minT);
  const x = padL + Math.max(0, Math.min(1, (selTick - minT) / span)) * plotW;

  g.ctx.strokeStyle = g.primary;
  g.ctx.lineWidth = 1.5;
  g.ctx.beginPath(); g.ctx.moveTo(x, padT); g.ctx.lineTo(x, g.h - padB); g.ctx.stroke();

  const label = 't=' + selTick;
  g.ctx.font = '10px monospace';
  const bw = g.ctx.measureText(label).width + 10;
  const bx = Math.max(padL, Math.min(g.w - padR - bw, x - bw / 2));
  g.ctx.fillStyle = g.primary;
  g.ctx.fillRect(bx, 1, bw, 14);
  g.ctx.fillStyle = '#ffffff';
  g.ctx.fillText(label, bx + 5, 11);
}

function drawSimTracks() {
  const snaps = STATE.snapshots;
  if (!snaps.length) { updateZoomControls(); return; }
  const last = snaps[snaps.length - 1];
  const m = last.metrics;
  const { minT, maxT } = getViewportBounds();
  updateZoomControls();

  document.getElementById('track-cpu-meta').textContent = `Tick ${snaps[0].tick}→${last.tick} | 完成 ${m.completed}`;
  document.getElementById('track-mem-meta').textContent = `PF=${m.pf} | Out=${m.swap_out} | In=${m.swap_in} | TLB缺失=${m.tlb_miss.toFixed(1)}%`;
  document.getElementById('track-disk-meta').textContent = `Seek=${m.seek} | GC=${m.ssd_gc} | 节流=${m.thermal}`;
  document.getElementById('track-irq-meta').textContent = `MemStall=${m.mem_cyc} | IRQ=${m.irq_cyc}`;

  const pidMap = new Map();
  snaps.forEach(s => {
    if (s.running_pid >= 0 && !pidMap.has(s.running_pid)) pidMap.set(s.running_pid, 'P' + s.running_pid);
    (s.procs || []).forEach(p => { pidMap.set(p.pid, p.name || ('P' + p.pid)); });
  });
  const pids = Array.from(pidMap.keys()).sort((a, b) => a - b);

  const density = document.documentElement.getAttribute('data-density') || 'normal';
  const rowPx = density === 'tall' ? 36 : (density === 'compact' ? 22 : 28);
  const minCpuH = density === 'tall' ? Math.max(220, Math.round(window.innerHeight * 0.28))
                : (density === 'compact' ? 140 : Math.max(176, Math.round(window.innerHeight * 0.21)));
  const boxCpu = document.getElementById('box-cpu');
  const desiredH = Math.max(minCpuH, pids.length * rowPx + 44);
  if (boxCpu.style.height !== desiredH + 'px') boxCpu.style.height = desiredH + 'px';

  // 若 CPU 轨道外层出现纵向滚动条，将下方三轨右侧补偿同样宽度，保证 4 轨像素级严格对齐！
  const cpuScroll = boxCpu.parentElement;
  const sbComp = cpuScroll ? Math.max(0, cpuScroll.offsetWidth - cpuScroll.clientWidth) : 0;
  const padL = TRACK_PAD_L;
  const padR_cpu = TRACK_PAD_R;
  const padR_sub = TRACK_PAD_R + sbComp;

  // 1. CPU Scheduling Track
  const g1 = setupCanvas('cv-cpu');
  if (g1) {
    const { ctx, w, h } = g1;
    const padT = 18, padB = 22;
    const plotW = w - padL - padR_cpu, plotH = h - padT - padB;
    const rows = Math.max(1, pids.length);
    const rowH = plotH / rows;
    const span = Math.max(1, maxT - minT);

    pids.forEach((pid, ri) => {
      const y = padT + ri * rowH;
      if (ri % 2 === 1) {
        ctx.fillStyle = g1.surface2;
        ctx.fillRect(padL, y, plotW, rowH);
      }
      ctx.strokeStyle = g1.border; ctx.lineWidth = 1;
      ctx.beginPath(); ctx.moveTo(padL, y + rowH); ctx.lineTo(w - padR_cpu, y + rowH); ctx.stroke();
      ctx.fillStyle = g1.text; ctx.font = '11px monospace';
      const nm = String(pidMap.get(pid) || '').slice(0, 7);
      ctx.fillText(`P${pid} ${nm}`, 6, y + rowH * 0.65);
    });

    ctx.save();
    ctx.beginPath(); ctx.rect(padL, padT, plotW, plotH); ctx.clip();
    for (let i = 1; i < snaps.length; i++) {
      const prev = snaps[i - 1], cur = snaps[i];
      if (cur.tick < minT || prev.tick > maxT) continue;
      const x1 = padL + ((prev.tick - minT) / span) * plotW;
      const x2 = padL + ((cur.tick - minT) / span) * plotW;
      const bw = Math.max(1.2, x2 - x1 - (x2 - x1 > 3 ? 0.5 : 0));

      const stateByPid = new Map();
      (cur.procs || []).forEach(p => stateByPid.set(p.pid, p.state));
      if (cur.running_pid >= 0) stateByPid.set(cur.running_pid, 'RUNNING');

      pids.forEach((pid, ri) => {
        const st = stateByPid.get(pid);
        if (!st) return;
        const y = padT + ri * rowH;
        if (st === 'RUNNING') {
          ctx.fillStyle = pidColor(pid);
          ctx.fillRect(x1, y + 3, bw, Math.max(4, rowH - 6));
        } else if (st.includes('BLOCK')) {
          ctx.fillStyle = g1.warn;
          ctx.globalAlpha = 0.55;
          ctx.fillRect(x1, y + rowH * 0.35, bw, Math.max(3, rowH * 0.3));
          ctx.globalAlpha = 1.0;
        }
      });
    }
    ctx.restore();

    drawXAxisTicks(g1, padL, padR_cpu, h - padB, minT, maxT);
    drawHoverLine(g1, padL, padR_cpu, padT, padB, minT, maxT);
    drawPlayheadTick(g1, padL, padR_cpu, padT, padB, minT, maxT);
  }

  // 2~4. 取消粗分桶涂抹，在所有缩放倍率下与 CPU 轨使用完全一致的 [prev.tick, cur.tick] 坐标公式！
  drawMirroredTrack('cv-mem', snaps, minT, maxT, padR_sub, s => s.delta.pf, s => s.delta.swap_out + s.delta.swap_in, 'PF ↑', 'Swap ↓', '次', '页', '#06b6d4', '#ef4444');
  drawMirroredTrack('cv-disk', snaps, minT, maxT, padR_sub, s => s.delta.seek, s => s.delta.ssd_gc + s.delta.thermal, 'Seek ↑', 'GC/Th ↓', '道', '次', '#4f46e5', '#f59e0b');
  drawMirroredTrack('cv-irq', snaps, minT, maxT, padR_sub, s => s.delta.mem_cyc, s => s.delta.irq_cyc, 'Mem ↑', 'IRQ ↓', 'cyc', 'cyc', '#f59e0b', '#10b981');
}

function drawMirroredTrack(id, snaps, minT, maxT, padR, fnUp, fnDn, lblUp, lblDn, unitUp, unitDn, colUp, colDn) {
  const g = setupCanvas(id);
  if (!g) return;
  const { ctx, w, h } = g;
  const padL = TRACK_PAD_L, padT = 18, padB = 20;
  const plotW = w - padL - padR, plotH = h - padT - padB;
  const midY = padT + plotH / 2;
  const halfH = plotH / 2 - 4;
  const span = Math.max(1, maxT - minT);

  // 直接按真实 [prev.tick, cur.tick] 区间收集事件，不做跨周期粗分桶，确保 1x~20x 下与 CPU 轨边缘严丝合缝！
  const bars = [];
  let maxUp = 0, maxDn = 0;
  for (let i = 1; i < snaps.length; i++) {
    const prev = snaps[i - 1], cur = snaps[i];
    if (cur.tick < minT || prev.tick > maxT) continue;
    const u = fnUp(cur), d = fnDn(cur);
    if (u > 0 || d > 0) {
      bars.push({ t1: prev.tick, t2: cur.tick, u, d });
      if (u > maxUp) maxUp = u;
      if (d > maxDn) maxDn = d;
    }
  }
  const scaleUp = Math.max(1, maxUp);
  const scaleDn = Math.max(1, maxDn);

  ctx.strokeStyle = g.border; ctx.lineWidth = 1;
  ctx.beginPath(); ctx.moveTo(padL, midY); ctx.lineTo(w - padR, midY); ctx.stroke();

  ctx.font = '10px monospace';
  ctx.fillStyle = colUp;
  ctx.fillText(lblUp, 6, padT + 10);
  ctx.fillStyle = g.muted;
  ctx.fillText(maxUp > 0 ? `max ${maxUp}${unitUp}` : '0', 6, padT + 22);

  ctx.fillStyle = colDn;
  ctx.fillText(lblDn, 6, h - padB - 13);
  ctx.fillStyle = g.muted;
  ctx.fillText(maxDn > 0 ? `max ${maxDn}${unitDn}` : '0', 6, h - padB - 2);

  ctx.save();
  ctx.beginPath(); ctx.rect(padL, padT, plotW, plotH); ctx.clip();
  bars.forEach(b => {
    const x1 = padL + ((b.t1 - minT) / span) * plotW;
    const x2 = padL + ((b.t2 - minT) / span) * plotW;
    const bw = Math.max(1.2, x2 - x1 - (x2 - x1 > 3 ? 0.5 : 0));
    if (b.u > 0) {
      const bh = Math.max(2, (b.u / scaleUp) * halfH);
      ctx.fillStyle = colUp;
      ctx.fillRect(x1, midY - bh - 0.5, bw, bh);
    }
    if (b.d > 0) {
      const bh = Math.max(2, (b.d / scaleDn) * halfH);
      ctx.fillStyle = colDn;
      ctx.fillRect(x1, midY + 1, bw, bh);
    }
  });
  ctx.restore();

  drawXAxisTicks(g, padL, padR, h - padB, minT, maxT);
  drawHoverLine(g, padL, padR, padT, padB, minT, maxT);
  drawPlayheadTick(g, padL, padR, padT, padB, minT, maxT);
}

// 悬停浮动数值卡片（精确显示该 Tick 的所有子系统增量与进程状态）
function showTrackTooltip(clientX, clientY, targetTick) {
  const tt = document.getElementById('track-tooltip');
  const snaps = STATE.snapshots;
  if (!snaps.length) { tt.style.display = 'none'; return; }

  let idx = snaps.length - 1;
  for (let i = 1; i < snaps.length; i++) {
    if (targetTick <= snaps[i].tick) { idx = i; break; }
  }
  const cur = snaps[idx];
  const prev = snaps[Math.max(0, idx - 1)];
  const d = cur.delta;
  const rProc = (cur.procs || []).find(p => p.pid === cur.running_pid);
  const cpuTxt = cur.running_pid >= 0 ? `P${cur.running_pid}${rProc ? ' (' + rProc.name + ')' : ''}` : 'IDLE';
  const hddHead = (cur.disks && cur.disks.length) ? `Head=${cur.disks[0].head}` : '';
  const tickTitle = (cur.tick - prev.tick > 1) ? `Tick ${prev.tick} → ${cur.tick}` : `Tick ${cur.tick}`;

  tt.innerHTML = `
    <div class="tt-hdr">${tickTitle} · CPU: ${cpuTxt}</div>
    <div class="tt-row"><span class="tt-k">缺页 / 换页</span><span class="tt-v">PF +${d.pf}次 · Swap +${d.swap_out}出/+${d.swap_in}入</span></div>
    <div class="tt-row"><span class="tt-k">磁盘寻道增量</span><span class="tt-v">+${d.seek} 磁道 ${hddHead}</span></div>
    <div class="tt-row"><span class="tt-k">SSD GC / 热节流</span><span class="tt-v">GC +${d.ssd_gc}次 · 节流 +${d.thermal}次</span></div>
    <div class="tt-row"><span class="tt-k">访存硬件停顿</span><span class="tt-v">Mem +${d.mem_cyc} 周期</span></div>
    <div class="tt-row"><span class="tt-k">APIC 中断服务</span><span class="tt-v">IRQ +${d.irq_cyc} 周期</span></div>
  `;
  tt.style.display = 'block';
  const tw = tt.offsetWidth || 240, th = tt.offsetHeight || 130;
  let left = clientX + 14, top = clientY + 14;
  if (left + tw > window.innerWidth - 10) left = clientX - tw - 14;
  if (top + th > window.innerHeight - 10) top = clientY - th - 14;
  tt.style.left = Math.max(8, left) + 'px';
  tt.style.top = Math.max(8, top) + 'px';
}

function hideTrackTooltip() {
  document.getElementById('track-tooltip').style.display = 'none';
  if (STATE.hoverTick !== null) {
    STATE.hoverTick = null;
    drawSimTracks();
  }
}

// 横轴缩放按钮与平移滑块
document.getElementById('btn-zoom-in').onclick = () => applyZoom(0.6, 0.5);
document.getElementById('btn-zoom-out').onclick = () => applyZoom(1.65, 0.5);
document.getElementById('btn-zoom-reset').onclick = () => {
  STATE.viewMinT = null; STATE.viewMaxT = null;
  drawSimTracks();
};
document.getElementById('rng-pan').addEventListener('input', ev => {
  if (!STATE.snapshots.length || STATE.viewMinT === null) return;
  const { minT, maxT, gMin, gMax } = getViewportBounds();
  const vSpan = maxT - minT;
  const maxOffset = Math.max(0, (gMax - gMin) - vSpan);
  const ratio = parseInt(ev.target.value, 10) / 1000;
  STATE.viewMinT = gMin + ratio * maxOffset;
  STATE.viewMaxT = STATE.viewMinT + vSpan;
  drawSimTracks();
});

// 四条轨道同步交互：
// - 非坐标轴区（左侧标签区 x < TRACK_PAD_L 或右侧边缘 x > w - padR）：滚轮自然上下翻页
// - 坐标轴绘图区内：滚轮缩放、左键按住横向拖拽平移、单击回溯快照、悬停显示精确数值
['cv-cpu','cv-mem','cv-disk','cv-irq'].forEach(id => {
  const cv = document.getElementById(id);

  function getTrackMetrics(ev) {
    const rect = cv.getBoundingClientRect();
    const x = ev.clientX - rect.left;
    const boxCpu = document.getElementById('box-cpu');
    const sbComp = (id !== 'cv-cpu' && boxCpu && boxCpu.parentElement)
      ? Math.max(0, boxCpu.parentElement.offsetWidth - boxCpu.parentElement.clientWidth) : 0;
    const padR = TRACK_PAD_R + sbComp;
    const plotW = Math.max(1, rect.width - TRACK_PAD_L - padR);
    const inPlot = (x >= TRACK_PAD_L && x <= rect.width - padR);
    const rel = Math.max(0, Math.min(1, (x - TRACK_PAD_L) / plotW));
    return { rect, x, plotW, rel, inPlot };
  }

  cv.addEventListener('wheel', ev => {
    if (!STATE.snapshots.length) return;
    const tm = getTrackMetrics(ev);
    // 鼠标位于左侧坐标轴标签区或右侧坐标轴之外时，不拦截滚轮，直接上下翻页
    if (!tm.inPlot) return;
    ev.preventDefault();
    if (ev.shiftKey) {
      const { minT, maxT } = getViewportBounds();
      panByDeltaTicks((ev.deltaY > 0 ? 1 : -1) * (maxT - minT) * 0.18);
    } else {
      applyZoom(ev.deltaY < 0 ? 0.78 : 1.28, tm.rel);
    }
  }, { passive: false });

  let dragStartX = 0, dragStartMinT = 0, dragging = false, moved = false;
  cv.addEventListener('mousedown', ev => {
    if (ev.button !== 0 || !STATE.snapshots.length) return;
    const tm = getTrackMetrics(ev);
    if (!tm.inPlot) return;
    dragging = true; moved = false;
    dragStartX = ev.clientX;
    dragStartMinT = getViewportBounds().minT;
    cv.classList.add('grabbing');
    document.getElementById('track-tooltip').style.display = 'none';
  });

  cv.addEventListener('mousemove', ev => {
    const tm = getTrackMetrics(ev);
    if (!tm.inPlot) {
      cv.style.cursor = 'default';
      hideTrackTooltip();
      return;
    }
    const zoomed = (STATE.viewMinT !== null);
    cv.style.cursor = dragging ? 'grabbing' : (zoomed ? 'grab' : 'crosshair');
    if (!STATE.snapshots.length || dragging) return;
    const { minT, maxT } = getViewportBounds();
    const t = minT + tm.rel * (maxT - minT);
    STATE.hoverTick = t;
    drawSimTracks();
    showTrackTooltip(ev.clientX, ev.clientY, t);
  });

  cv.addEventListener('mouseleave', () => {
    if (!dragging) hideTrackTooltip();
  });

  window.addEventListener('mousemove', ev => {
    if (!dragging) return;
    const dx = ev.clientX - dragStartX;
    if (Math.abs(dx) >= 4) moved = true;
    if (!moved) return;
    if (STATE.viewMinT === null) return; // 全景 1x 时无需平移
    const tm = getTrackMetrics(ev);
    const { minT, maxT, gMin, gMax } = getViewportBounds();
    const vSpan = maxT - minT;
    const dt = -(dx / tm.plotW) * vSpan;
    const nMin = Math.max(gMin, Math.min(gMax - vSpan, dragStartMinT + dt));
    STATE.viewMinT = nMin;
    STATE.viewMaxT = nMin + vSpan;
    drawSimTracks();
  });

  window.addEventListener('mouseup', ev => {
    if (!dragging) return;
    dragging = false;
    cv.classList.remove('grabbing');
    if (moved) return;
    const snaps = STATE.snapshots;
    if (!snaps.length) return;
    const tm = getTrackMetrics(ev);
    if (!tm.inPlot) return;
    const { minT, maxT } = getViewportBounds();
    const targetTick = minT + tm.rel * (maxT - minT);
    let bestIdx = 0, bestDist = Infinity;
    snaps.forEach((s, i) => {
      const d = Math.abs(s.tick - targetTick);
      if (d < bestDist) { bestDist = d; bestIdx = i; }
    });
    STATE.selectedIdx = bestIdx;
    updateSimUI();
  });
});

/* ==================== 一键自检 ==================== */
async function triggerAccept() {
  document.querySelector('[data-tab="accept"]').click();
  setStatus('正在执行 W1~W4 完整自检，请稍候...');
  const btn = document.getElementById('btn-global-accept');
  btn.disabled = true;
  const res = await api('/api/accept/run', {});
  btn.disabled = false;
  if (!res.ok) { alert(res.error); setStatus(res.error); return; }
  STATE.lastAccept = res.result;
  renderAccept(res.result);
  loadHistory();
  setStatus(`自检完成：基础分 ${res.result.func_score}/60 | W4 参考分 ${res.result.w4_eval.score}/100`);
}
document.getElementById('btn-global-accept').onclick = triggerAccept;

function renderAccept(r) {
  const m4 = r.w4_metrics, ev = r.w4_eval;
  document.getElementById('kpi-func').textContent = `${r.func_score} / 60`;
  document.getElementById('kpi-func-sub').textContent = `PASS ${r.pass_cnt} 项 / FAIL ${r.fail_cnt} 项`;
  document.getElementById('kpi-w4-score').textContent = `${ev.score} / 100`;
  document.getElementById('kpi-w4-grade').textContent = `评级: ${ev.grade} · 综合提速比 ${ev.p_w4 >= 0 ? '+' : ''}${ev.p_w4}%`;
  document.getElementById('kpi-w4-tr').textContent = `${m4.total_cycles} / ${m4.avg_tat.toFixed(2)}`;
  document.getElementById('kpi-w4-tr-sub').textContent = `较基准 T ${ev.gt >= 0 ? '+' : ''}${ev.gt}% · R ${ev.gr >= 0 ? '+' : ''}${ev.gr}%`;
  document.getElementById('kpi-w4-w').textContent = `${m4.max_wtat.toFixed(2)}x`;
  const leaks = m4.leak_f + m4.leak_l + m4.leak_d;
  document.getElementById('kpi-w4-leak').textContent = `基准 45.33 | Leaks: ${m4.leak_f}/${m4.leak_l}/${m4.leak_d} ${leaks === 0 ? '✅' : '⚠️'}`;

  const pb = document.getElementById('accept-pass-badge');
  pb.textContent = r.fail_cnt === 0 ? '全部通过' : `${r.fail_cnt} 项待修复`;
  pb.className = 'tag ' + (r.fail_cnt === 0 ? 'ok' : 'err');

  document.getElementById('accept-check-list').innerHTML = r.checks.map(c => `
    <div class="check-item ${c.passed ? 'pass' : 'fail'}">
      <div class="check-top">
        <span>${c.passed ? '✓' : '✗'} [${c.wl}] ${c.name}</span>
        <span class="num">${c.earned} / ${c.pts}</span>
      </div>
      <div class="card-sub num">${c.detail}</div>
    </div>
  `).join('');

  const tot = Math.max(1, m4.exec_cyc + m4.mem_cyc + m4.irq_cyc + m4.idle_cyc);
  document.getElementById('accept-tot-cyc').textContent = `Total: ${tot} cycles`;
  const segs = [
    { k: 'Exec', v: m4.exec_cyc, c: '#10b981' },
    { k: 'Mem', v: m4.mem_cyc, c: '#f59e0b' },
    { k: 'IRQ', v: m4.irq_cyc, c: '#ef4444' },
    { k: 'Idle', v: m4.idle_cyc, c: '#64748b' },
  ];
  document.getElementById('accept-stack-bar').innerHTML = segs.map(s => {
    const pct = (100 * s.v / tot).toFixed(1);
    return `<div class="stack-seg" style="width:${pct}%;background:${s.c}" title="${s.k}: ${s.v} (${pct}%)">${pct >= 10 ? `${s.k} ${pct}%` : ''}</div>`;
  }).join('');

  document.getElementById('accept-hw-strip').innerHTML = [
    ['TLB 缺失率', m4.tlb_miss.toFixed(1) + '%'],
    ['DRAM 行冲突', m4.dram_conf + ' 次'],
    ['SSD GC / 节流', `${m4.ssd_gc} / ${m4.thermal}`],
    ['中断重配开销', m4.irq_reconf + ' 周期'],
  ].map(([k, v]) => `<div class="card" style="padding:8px 10px"><div class="kpi-label">${k}</div><div class="num" style="font-size:15px;font-weight:700;margin-top:2px">${v}</div></div>`).join('');

  const tipsHtml = (r.w4_tips || []).map(t => `<div class="hint-card err"><div class="hint-title">[自查提示]</div><div>${t}</div></div>`).join('');
  const hintsHtml = (r.hints || []).map(h => `<div class="hint-card ${h.level}"><div class="hint-title">${h.title}</div><div>${h.detail}</div></div>`).join('');
  document.getElementById('accept-hints').innerHTML = tipsHtml + hintsHtml;
  document.getElementById('accept-raw-w4').textContent = r.raw_w4 || '';
}

/* ==================== 硬件探测 ==================== */
document.getElementById('btn-run-probe').onclick = async () => {
  setStatus('正在编译并运行 probe/hw_probe_demo.cpp...');
  document.getElementById('probe-status').textContent = '运行中...';
  const res = await api('/api/probe/run', { recompile: true });
  if (!res.ok) {
    document.getElementById('probe-status').textContent = '失败';
    document.getElementById('probe-console').textContent = res.error;
    setStatus('硬件探测失败');
    return;
  }
  STATE.lastProbe = res;
  document.getElementById('probe-status').textContent = '运行完成';
  document.getElementById('probe-console').textContent = (res.compile_log ? '[编译输出]\n' + res.compile_log + '\n\n' : '') + res.raw;
  drawProbeCharts();
  setStatus('硬件微基准探测完成');
};

function drawSimpleBarChart(id, items, valKey, lblKey, color) {
  const g = setupCanvas(id);
  if (!g) return;
  const { ctx, w, h } = g;
  if (!items || !items.length) {
    ctx.fillStyle = g.muted; ctx.font = '12px sans-serif';
    ctx.fillText('点击上方按钮运行硬件探测后绘制', 16, h / 2);
    return;
  }
  const padL = 42, padR = 14, padT = 22, padB = 34;
  const plotW = w - padL - padR, plotH = h - padT - padB;
  const maxV = Math.max(1, ...items.map(i => i[valKey])) * 1.15;

  // 水平网格线与左 Y 轴刻度
  ctx.font = '10px monospace';
  for (let k = 0; k <= 3; k++) {
    const y = padT + (k / 3) * plotH;
    const val = maxV * (1 - k / 3);
    ctx.strokeStyle = g.border; ctx.lineWidth = 1;
    ctx.beginPath(); ctx.moveTo(padL, y); ctx.lineTo(w - padR, y); ctx.stroke();
    ctx.fillStyle = g.muted; ctx.textAlign = 'right';
    ctx.fillText(val >= 10 ? String(Math.round(val)) : val.toFixed(1), padL - 6, y + 3);
  }
  ctx.textAlign = 'left';

  const gap = plotW / items.length;
  const bw = Math.max(10, Math.min(42, gap * 0.56));
  const maxChars = Math.max(4, Math.floor((gap - 4) / 6.5));

  ctx.save();
  ctx.beginPath(); ctx.rect(padL, padT - 16, plotW, plotH + 18); ctx.clip();
  items.forEach((it, i) => {
    const v = it[valKey];
    const bh = Math.max(2, (v / maxV) * plotH);
    const x = padL + i * gap + (gap - bw) / 2;
    const y = h - padB - bh;
    ctx.fillStyle = color || g.primary;
    ctx.fillRect(x, y, bw, bh);
    ctx.fillStyle = g.text; ctx.font = '10.5px monospace'; ctx.textAlign = 'center';
    const vTxt = Number.isInteger(v) ? String(v) : v.toFixed(1);
    ctx.fillText(vTxt, x + bw / 2, Math.max(padT - 4, y - 4));
  });
  ctx.restore();

  // X 轴标签防重叠
  ctx.fillStyle = g.muted; ctx.font = '10px sans-serif'; ctx.textAlign = 'center';
  items.forEach((it, i) => {
    const cx = padL + i * gap + gap / 2;
    const lbl = String(it[lblKey]);
    const shortLbl = lbl.length > maxChars ? lbl.slice(0, maxChars - 1) + '…' : lbl;
    ctx.fillText(shortLbl, cx, h - padB + 15);
  });
  ctx.textAlign = 'left';
}

function drawProbeCharts() {
  const p = STATE.lastProbe ? STATE.lastProbe.parsed : { ws_series: [], disk_series: [], irq_series: [] };
  drawSimpleBarChart('cv-probe-ws', p.ws_series.map(x => ({ l: x.ws + '页', v: x.avg_cycles })), 'v', 'l', '#4f46e5');
  drawSimpleBarChart('cv-probe-disk', p.disk_series.map(x => ({ l: x.label, v: x.cycles })), 'v', 'l', '#06b6d4');
  drawSimpleBarChart('cv-probe-irq', p.irq_series.map(x => ({ l: 'w=' + x.window, v: x.cycles })), 'v', 'l', '#10b981');
}

/* ==================== 历史趋势（双 Y 轴）与双版本 Diff 报告 ==================== */
async function loadHistory() {
  const res = await api('/api/history');
  if (!res.ok) return;
  STATE.history = res;
  const st = res.log_stats;
  document.getElementById('hist-summary').textContent =
    `日志文件 ${st.files} 份 · 交互调试 ${st.interactive} 次 · 历史 W4 ${st.w4_runs} 次 · 本次会话 ${res.session_runs.length} 次`;
  populateDiffSelectors(res);
  drawHistoryTrend();
}

document.getElementById('btn-refresh-hist').onclick = loadHistory;
document.getElementById('btn-print-report').onclick = () => window.print();
document.getElementById('btn-export-png').onclick = () => {
  const cv = document.getElementById('cv-hist-trend');
  const a = document.createElement('a');
  a.download = 'minios_w4_trend.png';
  a.href = cv.toDataURL('image/png');
  a.click();
};

function getAllComparableRuns(h) {
  const list = [h.baseline];
  (h.log_w4_points || []).forEach(p => list.push(p));
  (h.session_runs || []).forEach(p => list.push(p));
  return list;
}

function populateDiffSelectors(h) {
  const list = getAllComparableRuns(h);
  const selA = document.getElementById('sel-diff-a');
  const selB = document.getElementById('sel-diff-b');
  const opts = list.map((r, i) => `<option value="${i}">${r.label} (T=${r.T}, 分=${r.score})</option>`).join('');
  selA.innerHTML = opts;
  selB.innerHTML = opts;
  selA.value = '0';
  selB.value = String(Math.max(0, list.length - 1));
  selA.onchange = renderDiffTable;
  selB.onchange = renderDiffTable;
  renderDiffTable();
}

function renderDiffTable() {
  if (!STATE.history) return;
  const list = getAllComparableRuns(STATE.history);
  const a = list[parseInt(document.getElementById('sel-diff-a').value, 10) || 0];
  const b = list[parseInt(document.getElementById('sel-diff-b').value, 10) || 0];
  if (!a || !b) return;
  const rows = [
    ['W4 参考效能分', a.score, b.score, 'higher', '分'],
    ['总完成时间 T', a.T, b.T, 'lower', '周期'],
    ['平均周转时间 R', a.R, b.R, 'lower', '周期'],
    ['最大带权周转 W', a.W, b.W, 'lower', '倍'],
    ['访存停顿 MemCycles', a.mem_cyc, b.mem_cyc, 'lower', '周期'],
    ['TLB 缺失率', a.tlb_miss, b.tlb_miss, 'lower', '%'],
    ['SSD 垃圾回收 GC', a.ssd_gc, b.ssd_gc, 'lower', '次'],
    ['中断重配开销', a.irq_reconf, b.irq_reconf, 'lower', '周期'],
  ];
  document.getElementById('diff-table-body').innerHTML = rows.map(([name, va, vb, dir, unit]) => {
    if (va === undefined && vb === undefined) return '';
    const fmt = v => v === undefined || v === null ? '--' : `${Number(v).toFixed(Number(v) % 1 ? 2 : 0)} ${unit}`;
    if (va === undefined || vb === undefined || va === null || vb === null) {
      return `<tr><td><b>${name}</b></td><td class="num">${fmt(va)}</td><td class="num">${fmt(vb)}</td><td class="num">--</td><td>--</td></tr>`;
    }
    const d = Number(vb) - Number(va);
    const pct = va ? (100 * d / va).toFixed(1) + '%' : '--';
    const good = (dir === 'lower' ? d < 0 : d > 0);
    const cls = d === 0 ? '' : (good ? 'delta-good' : 'delta-bad');
    const txt = d === 0 ? '持平' : (good ? '优化改善' : '有所回退');
    return `<tr>
      <td><b>${name}</b></td>
      <td class="num">${fmt(va)}</td>
      <td class="num">${fmt(vb)}</td>
      <td class="num ${cls}">${d > 0 ? '+' : ''}${d.toFixed(d % 1 ? 2 : 0)} (${pct})</td>
      <td class="${cls}">${txt}</td>
    </tr>`;
  }).join('');
}

function drawHistoryTrend() {
  const g = setupCanvas('cv-hist-trend');
  if (!g || !STATE.history) return;
  const pts = [...(STATE.history.log_w4_points || []), ...(STATE.history.session_runs || [])];
  const { ctx, w, h } = g;
  if (!pts.length) {
    ctx.fillStyle = g.muted; ctx.font = '13px sans-serif';
    ctx.fillText('暂无 W4 历史记录，请点击右上角“Run W1~W4”生成首条记录。', 20, h / 2);
    return;
  }
  const padL = 52, padR = 46, padT = 32, padB = 28;
  const plotW = w - padL - padR, plotH = h - padT - padB;
  const maxT = Math.ceil(Math.max(660, ...pts.map(p => p.T)) / 50) * 50;

  // 顶部独立图例区（绝不与曲线重叠）
  ctx.font = '11px sans-serif';
  ctx.fillStyle = g.primary; ctx.fillText('● 左轴：总周期 T (越低越好)', padL, 16);
  ctx.fillStyle = g.ok; ctx.fillText('● 右轴：参考效能分 0~100 (越高越好)', padL + 180, 16);
  ctx.fillStyle = g.warn; ctx.fillText('-- 基准 T=624', padL + 405, 16);

  // 网格线 + 左右双 Y 轴刻度
  ctx.font = '10px monospace';
  for (let k = 0; k <= 4; k++) {
    const y = padT + (k / 4) * plotH;
    const tVal = Math.round(maxT * (1 - k / 4));
    const sVal = Math.round(100 * (1 - k / 4));
    ctx.strokeStyle = g.border; ctx.lineWidth = 1;
    ctx.beginPath(); ctx.moveTo(padL, y); ctx.lineTo(w - padR, y); ctx.stroke();
    ctx.fillStyle = g.primary; ctx.textAlign = 'right';
    ctx.fillText(String(tVal), padL - 6, y + 3);
    ctx.fillStyle = g.ok; ctx.textAlign = 'left';
    ctx.fillText(String(sVal), w - padR + 6, y + 3);
  }
  ctx.textAlign = 'left';

  // 严格裁剪绘图区
  ctx.save();
  ctx.beginPath(); ctx.rect(padL, padT, plotW, plotH); ctx.clip();

  const baseY = padT + (1 - 624 / maxT) * plotH;
  ctx.strokeStyle = g.warn; ctx.setLineDash([4, 4]); ctx.lineWidth = 1.2;
  ctx.beginPath(); ctx.moveTo(padL, baseY); ctx.lineTo(w - padR, baseY); ctx.stroke();
  ctx.setLineDash([]);

  const xAt = i => padL + (pts.length === 1 ? plotW / 2 : (i / (pts.length - 1)) * plotW);

  ctx.strokeStyle = g.primary; ctx.lineWidth = 2;
  ctx.beginPath();
  pts.forEach((p, i) => {
    const x = xAt(i), y = padT + (1 - Math.min(maxT, p.T) / maxT) * plotH;
    if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
  });
  ctx.stroke();

  ctx.strokeStyle = g.ok; ctx.lineWidth = 2;
  ctx.beginPath();
  pts.forEach((p, i) => {
    const x = xAt(i), y = padT + (1 - Math.max(0, Math.min(100, p.score || 0)) / 100) * plotH;
    if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
  });
  ctx.stroke();

  pts.forEach((p, i) => {
    const x = xAt(i);
    const yT = padT + (1 - Math.min(maxT, p.T) / maxT) * plotH;
    const yS = padT + (1 - Math.max(0, Math.min(100, p.score || 0)) / 100) * plotH;
    ctx.fillStyle = g.primary; ctx.beginPath(); ctx.arc(x, yT, 3.5, 0, Math.PI * 2); ctx.fill();
    ctx.fillStyle = g.ok; ctx.beginPath(); ctx.arc(x, yS, 3.5, 0, Math.PI * 2); ctx.fill();
  });
  ctx.restore();

  // X 轴标签按间距自动抽稀（最多 10 个）
  const step = Math.max(1, Math.ceil(pts.length / 10));
  ctx.fillStyle = g.muted; ctx.font = '10px monospace'; ctx.textAlign = 'center';
  for (let i = 0; i < pts.length; i += step) {
    ctx.fillText(`#${i + 1}`, xAt(i), h - 8);
  }
  if ((pts.length - 1) % step !== 0) {
    ctx.fillText(`#${pts.length}`, xAt(pts.length - 1), h - 8);
  }
  ctx.textAlign = 'left';
}

function redrawAllCharts() {
  drawSimTracks();
  drawProbeCharts();
  drawHistoryTrend();
}
const savedDensity = localStorage.getItem('minios_density') || 'normal';
document.documentElement.setAttribute('data-density', savedDensity);
const selDensity = document.getElementById('sel-density');
selDensity.value = savedDensity;
selDensity.onchange = () => {
  document.documentElement.setAttribute('data-density', selDensity.value);
  localStorage.setItem('minios_density', selDensity.value);
  requestAnimationFrame(redrawAllCharts);
};

let resizeRaf = null;
function scheduleRedraw() {
  if (resizeRaf) cancelAnimationFrame(resizeRaf);
  resizeRaf = requestAnimationFrame(() => { resizeRaf = null; redrawAllCharts(); });
}
window.addEventListener('resize', scheduleRedraw);
if (typeof ResizeObserver !== 'undefined') {
  const ro = new ResizeObserver(scheduleRedraw);
  const tp = document.querySelector('.tracks-pane');
  if (tp) ro.observe(tp);
}
initApp();
</script>
</body>
</html>
"""


# ==================== HTTP 服务器与启动入口 ====================

SIM_MGR = SimSessionManager()


class StudioHandler(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass

    def _send_json(self, obj, status=200):
        data = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(data)

    def _read_json(self):
        length = int(self.headers.get("Content-Length", "0") or "0")
        if length <= 0:
            return {}
        raw = self.rfile.read(length)
        try:
            return json.loads(raw.decode("utf-8"))
        except Exception:
            return {}

    def do_GET(self):
        parsed = urllib.parse.urlparse(self.path)
        if parsed.path in ("/", "/index.html"):
            data = HTML_PAGE.encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
        elif parsed.path == "/api/info":
            bs = get_build_status()
            self._send_json({
                "ok": True,
                "root": ROOT_DIR,
                "exe_path": bs["exe_path"],
                "exe_exists": bs["exe_exists"],
                "exe_mtime": bs["exe_mtime"],
                "exe_mtime_str": bs["exe_mtime_str"],
                "src_dirty": bs["src_dirty"],
                "member": parse_member_config(),
                "owner": get_owner_cache_status(),
                "workloads": list_workloads(),
            })
        elif parsed.path == "/api/history":
            self._send_json(read_local_telemetry_history())
        else:
            self._send_json({"ok": False, "error": "Not Found"}, status=404)

    def do_POST(self):
        parsed = urllib.parse.urlparse(self.path)
        body = self._read_json()
        if parsed.path == "/api/sim/start":
            self._send_json(SIM_MGR.start(body.get("workload", "W1")))
        elif parsed.path == "/api/sim/step":
            self._send_json(SIM_MGR.step(body.get("n", 1)))
        elif parsed.path == "/api/sim/run":
            self._send_json(SIM_MGR.run_to_end())
        elif parsed.path == "/api/sim/check_dl":
            self._send_json(SIM_MGR.check_deadlock())
        elif parsed.path == "/api/sim/note":
            self._send_json(SIM_MGR.add_note(body.get("msg", "")))
        elif parsed.path == "/api/sim/stop":
            self._send_json(SIM_MGR.stop())
        elif parsed.path == "/api/accept/run":
            self._send_json(run_full_acceptance())
        elif parsed.path == "/api/probe/run":
            self._send_json(run_hardware_probe(bool(body.get("recompile", True))))
        elif parsed.path == "/api/owner/reset":
            self._send_json(reset_owner_cache())
        else:
            self._send_json({"ok": False, "error": "Not Found"}, status=404)


class ThreadingHTTPServer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def find_free_port(preferred=8765):
    for p in (preferred, 0):
        s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        try:
            s.bind(("127.0.0.1", p))
            port = s.getsockname()[1]
            s.close()
            return port
        except OSError:
            s.close()
    return 8765


def launch_browser_app(url):
    if IS_WIN:
        candidates = [
            shutil.which("msedge"),
            r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
            r"C:\Program Files\Microsoft\Edge\Application\msedge.exe",
            shutil.which("chrome"),
            r"C:\Program Files\Google\Chrome\Application\chrome.exe",
        ]
        for exe in candidates:
            if exe and os.path.isfile(exe):
                try:
                    subprocess.Popen([exe, "--app=" + url, "--window-size=1360,860"])
                    return
                except Exception:
                    pass
    try:
        webbrowser.open(url)
    except Exception:
        pass


def main():
    parser = argparse.ArgumentParser(description="MiniOS Studio - 专业剖析工作台 (零侵入图形界面)")
    parser.add_argument("--port", type=int, default=8765, help="监听端口 (默认 8765，占用时自动切换)")
    parser.add_argument("--no-browser", action="store_true", help="仅启动服务，不自动打开浏览器窗口")
    args = parser.parse_args()

    port = find_free_port(args.port)
    url = "http://127.0.0.1:%d" % port
    server = ThreadingHTTPServer(("127.0.0.1", port), StudioHandler)

    print("================================================================")
    print("  MiniOS Studio · 专业剖析工作台 (零侵入 · 零第三方依赖)")
    print("  项目根目录 : %s" % ROOT_DIR)
    print("  访问地址   : %s" % url)
    print("  退出方式   : 在本窗口按 Ctrl+C 停止服务")
    print("================================================================")

    if not args.no_browser:
        threading.Timer(0.6, launch_browser_app, args=(url,)).start()

    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\n[MiniOS Studio] 正在停止服务...")
    finally:
        SIM_MGR.stop()
        server.server_close()


if __name__ == "__main__":
    main()

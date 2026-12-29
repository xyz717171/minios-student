# -*- coding: utf-8 -*-
"""
MiniOS 学生端统一自检与性能剖析脚本（W1~W4 公开工作负载，v16）
  - 第一部分：W1~W3 基础功能正确性校验（满分 60 分）
  - 第二部分：W4 公开综合负载物理周期剖析与参考效能分（0~100 整数分，不计入最终成绩）
"""
import os
import re
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
IS_WIN = (os.name == "nt")
EXE = os.path.join(ROOT, "MiniOS.exe" if IS_WIN else "MiniOS")

# 教材基准实现在公开负载 W4 上的物理时钟参考锚点（T_W4^(0), R_W4^(0), W_W4^(0)）
W4_BASE_T = 624.0
W4_BASE_R = 188.50
W4_BASE_W = 45.33


def run_cmd(args):
    cmd = [EXE] + args + ["--trigger", "accept"]
    proc = subprocess.run(cmd, cwd=ROOT, capture_output=True)
    out = proc.stdout.decode("gbk", errors="replace") + "\n" + proc.stderr.decode("gbk", errors="replace")
    return proc.returncode, out


def parse_metrics(out):
    m = {}
    patterns = {
        "total_cycles": r"TotalTicks=(\d+)",
        "completed": r"CompletedProcs=(\d+)",
        "avg_tat": r"AvgTurnaround=([0-9.]+)",
        "max_wtat": r"MaxWeightedTurnaround=([0-9.]+)",
        "mem_acc": r"MemAccesses=(\d+)",
        "pf": r"PageFaults=(\d+)",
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
        "thermal_throt": r"ThermalThrottles=(\d+)",
        "irq_reconf": r"IrqReconfCycles=(\d+)",
        "leak_f": r"Frames=(\d+)",
        "leak_l": r"Locks=(\d+)",
        "leak_d": r"DiskBlocks=(\d+)",
        "skipped": r"共跳过\s*(\d+)\s*条",
        "au_mmu_calls": r"HalAudit: MmuCalls=(\d+)",
        "au_mmu_stall": r"MmuStall=(\d+)",
        "au_disk_calls": r"DiskCalls=(\d+)",
        "au_irq_total": r"IrqTotal=(\d+)",
        "au_hal_ticks": r"HalTicks=(\d+)",
        "au_min_procs": r"MinProcs=(\d+)",
        "au_min_mmu": r"MinMmu=(\d+)",
        "au_min_disk": r"MinDisk=(\d+)",
        "au_min_exec": r"MinExec=(\d+)",
        "acct_spawned": r"HalAcct: Spawned=(\d+)",
        "acct_exited": r"HalAcct:.*?Exited=(\d+)",
        "acct_avg_tat": r"HalAcct:.*?AvgTat=([0-9.]+)",
        "acct_max_wtat": r"HalAcct:.*?MaxWTat=([0-9.]+)",
        "acct_sum_svc": r"HalAcct:.*?SumSvc=(\d+)",
    }
    for k, pat in patterns.items():
        r = re.search(pat, out)
        if r:
            m[k] = float(r.group(1)) if "." in r.group(1) else int(r.group(1))
        else:
            m[k] = 0
    m["has_hal_audit"] = ("HalAudit:" in out)
    m["has_hal_acct"] = ("HalAcct:" in out)
    return m


def collect_w4_diagnostics(m):
    """面向学生的温和排错护栏：检测进程记账或内核计费遗漏，帮助提前发现无心误改。"""
    tips = []
    if m.get("has_hal_audit", False):
        if m["mem_cyc"] < m["au_mmu_stall"]:
            tips.append("访存停顿周期(%d)低于硬件层观测值(%d)，请检查是否误改了 Kernel.cpp 中的 mem_stall_cycles_ 计费语句。" % (
                m["mem_cyc"], m["au_mmu_stall"]))
        if m["irq_cyc"] < m["au_irq_total"]:
            tips.append("中断停顿周期(%d)低于硬件层观测值(%d)，请检查是否误改了 Kernel.cpp 中的 irq_stall_cycles_ 计费语句。" % (
                m["irq_cyc"], m["au_irq_total"]))
        if m["au_min_exec"] > 0 and m["exec_cyc"] < m["au_min_exec"]:
            tips.append("有效执行周期(%d)低于工作负载理论下界(%d)，请检查指令执行循环是否存在提前跳过。" % (
                m["exec_cyc"], m["au_min_exec"]))
        if m["au_min_mmu"] > 0 and m["au_mmu_calls"] < m["au_min_mmu"]:
            tips.append("访存调用次数(%d)低于理论下界(%d)，请确认所有访存均经由底层 MMU 接口完成。" % (
                m["au_mmu_calls"], m["au_min_mmu"]))
        if m["au_min_disk"] > 0 and m["au_disk_calls"] < m["au_min_disk"]:
            tips.append("磁盘服务调用次数(%d)低于理论下界(%d)，请确认磁盘 I/O 均经由底层磁盘计费接口完成。" % (
                m["au_disk_calls"], m["au_min_disk"]))
    if m.get("has_hal_acct", False):
        if (m["au_min_procs"] > 0 and m["acct_spawned"] < m["au_min_procs"]) or m["acct_exited"] != m["completed"]:
            tips.append("系统进程记账与完成数不一致(Spawn=%d, Exit=%d, Completed=%d)，请检查进程退出/强制终止时是否正确触发了 OnProcessTerminated 资源回收与记账流程。" % (
                m["acct_spawned"], m["acct_exited"], m["completed"]))
        elif m["acct_exited"] > 0:
            if abs(m["avg_tat"] - m["acct_avg_tat"]) > 0.50:
                tips.append("上报的平均周转时间(%.2f)与系统记账(%.2f)存在偏差，请检查 PCB 创建时间或周转时间累加逻辑。" % (
                    m["avg_tat"], m["acct_avg_tat"]))
            if abs(m["max_wtat"] - m["acct_max_wtat"]) > 0.50:
                tips.append("上报的最大带权周转(%.2f)与系统记账(%.2f)存在偏差，请检查服务周期累加或带权周转更新逻辑。" % (
                    m["max_wtat"], m["acct_max_wtat"]))
            if (m["au_min_exec"] > 0 and m["acct_sum_svc"] < m["au_min_exec"]) or m["acct_sum_svc"] > (m["exec_cyc"] + m["completed"] + 1):
                tips.append("进程服务周期记账总和(%d)与执行周期(%d)不匹配，请检查 PCB::AddServiceTick() 调用。" % (
                    m["acct_sum_svc"], m["exec_cyc"]))
    return tips


def main():
    if not os.path.exists(EXE):
        print("[ERROR] 未找到可执行文件: %s" % EXE)
        print("        请先在 Dev-C++ 中打开 MiniOS.dev 按 F9 编译。")
        sys.exit(1)

    checks = []
    def add_check(name, pts, cond, detail):
        checks.append((name, pts if cond else 0, pts, cond, detail))

    # ---- 第一部分：W1~W3 基础功能校验（60分）----
    rc1, out1 = run_cmd(["--workload", os.path.join(ROOT, "workloads/w1_lifecycle_ipc.wk")])
    m1 = parse_metrics(out1)
    ok1 = (rc1 == 0 and m1["skipped"] == 0 and m1["completed"] >= 4 and m1["total_cycles"] < 20000)
    add_check("W1-进程创建与fork/wait调度", 8, ok1, "Comp=%d, Cycles=%d, Skip=%d" % (m1["completed"], m1["total_cycles"], m1["skipped"]))
    add_check("W1-死锁检测与自动恢复", 6, ok1 and m1["dl_det"] >= 1 and m1["dl_rec"] >= 1, "Det=%d, Rec=%d" % (m1["dl_det"], m1["dl_rec"]))
    add_check("W1-进程退出零资源泄漏", 6, ok1 and (m1["leak_f"] + m1["leak_l"] + m1["leak_d"]) == 0, "Leaks=%d/%d/%d" % (m1["leak_f"], m1["leak_l"], m1["leak_d"]))

    rc2, out2 = run_cmd(["--workload", os.path.join(ROOT, "workloads/w2_vm_swap.wk")])
    m2 = parse_metrics(out2)
    ok2 = (rc2 == 0 and m2["skipped"] == 0 and m2["mem_acc"] >= 20 and m2["pf"] >= 4 and m2["completed"] >= 2)
    add_check("W2-缺页中断捕获与指令重执", 10, ok2, "Acc=%d, PF=%d, Comp=%d" % (m2["mem_acc"], m2["pf"], m2["completed"]))
    add_check("W2-脏页换出与对换区换入", 6, ok2 and m2["swap_out"] >= 1 and m2["swap_in"] >= 1, "Out=%d, In=%d" % (m2["swap_out"], m2["swap_in"]))
    add_check("W2-虚拟内存零页框泄漏", 4, ok2 and (m2["leak_f"] + m2["leak_l"] + m2["leak_d"]) == 0, "Leaks=%d/%d/%d" % (m2["leak_f"], m2["leak_l"], m2["leak_d"]))

    rc3, out3 = run_cmd(["--workload", os.path.join(ROOT, "workloads/w3_dev_disk.wk")])
    m3 = parse_metrics(out3)
    ok3 = (rc3 == 0 and m3["skipped"] == 0 and m3["completed"] >= 3 and m3["seek"] > 0)
    add_check("W3-设备互斥与磁盘I/O调度", 12, ok3, "Comp=%d, Seek=%d, Skip=%d" % (m3["completed"], m3["seek"], m3["skipped"]))
    add_check("W3-磁盘块位示图零泄漏", 8, ok3 and (m3["leak_f"] + m3["leak_l"] + m3["leak_d"]) == 0, "Leaks=%d/%d/%d" % (m3["leak_f"], m3["leak_l"], m3["leak_d"]))

    pass_cnt = sum(1 for c in checks if c[3])
    fail_cnt = len(checks) - pass_cnt
    func_score = sum(c[1] for c in checks)

    print("==================================================================")
    print("  MiniOS 学生自检报告（一）：基础功能校验 W1~W3（满分 60 分）")
    print("==================================================================")
    for name, earned, pts, ok, detail in checks:
        print("%-6s %-24s %2d / %2d  (%s)" % ("[PASS]" if ok else "[FAIL]", name, earned, pts, detail))
    print("------------------------------------------------------------------")
    print("基础功能汇总: PASS=%d, FAIL=%d | 自检得分: %d / 60" % (pass_cnt, fail_cnt, func_score))

    # ---- 第二部分：W4 公开参考负载剖析与参考效能分 ----
    rc4, out4 = run_cmd(["--case", "0"])
    m4 = parse_metrics(out4)
    w4_ok = (rc4 == 0 and m4["skipped"] == 0 and m4["completed"] >= 4 and (m4["leak_f"] + m4["leak_l"] + m4["leak_d"]) == 0)

    print("\n==================================================================")
    print("  MiniOS 学生自检报告（二）：公开综合负载 W4 性能剖析")
    print("==================================================================")
    if not w4_ok:
        print("[FAIL] W4 未通过正确性校验（Skipped=%d, Completed=%d, Leaks=%d/%d/%d）" % (
            m4["skipped"], m4["completed"], m4["leak_f"], m4["leak_l"], m4["leak_d"]))
        print("W4 公开负载参考效能分: 0 / 100（请先补全基础功能并消除资源泄漏）")
    else:
        tot = max(1, m4["total_cycles"])
        gt = (W4_BASE_T - m4["total_cycles"]) / W4_BASE_T
        gr = (W4_BASE_R - m4["avg_tat"]) / W4_BASE_R
        w_invalid = (m4["max_wtat"] < 1.0)
        gw = 0.0 if w_invalid else ((W4_BASE_W - m4["max_wtat"]) / W4_BASE_W)
        gw4 = 0.4 * gt + 0.4 * gr + 0.2 * gw
        s_w4 = int(max(0, min(100, round(60.0 + 200.0 * gw4))))
        print("  总完成时间 T_W4          : %4d 周期  (教材基准: %.0f, 改善 %+.1f%%)" % (m4["total_cycles"], W4_BASE_T, gt * 100.0))
        print("  平均周转时间 R_W4        : %6.2f 周期 (教材基准: %.2f, 改善 %+.1f%%)" % (m4["avg_tat"], W4_BASE_R, gr * 100.0))
        if w_invalid:
            print("  最大带权周转时间 W_W4    : %6.2f 倍   [WARN: W<1.0 异常，请检查 max_weighted_turnaround_ 更新，改善率按 0.0%% 计]" % m4["max_wtat"])
        else:
            print("  最大带权周转时间 W_W4    : %6.2f 倍   (教材基准: %.2f, 改善 %+.1f%%)" % (m4["max_wtat"], W4_BASE_W, gw * 100.0))
        print("  ------------------ 物理时钟周期构成剖析 ------------------")
        print("  有效指令执行 (Exec)      : %4d (%5.1f%%)" % (m4["exec_cyc"], 100.0 * m4["exec_cyc"] / tot))
        print("  访存硬件停顿 (Mem)       : %4d (%5.1f%%)  [TLB缺失率=%.1f%%, DRAM行冲突=%d]" % (
            m4["mem_cyc"], 100.0 * m4["mem_cyc"] / tot, m4["tlb_miss"], m4["dram_conf"]))
        print("  中断服务占用 (IRQ)       : %4d (%5.1f%%)  [中断窗口重配开销=%d]" % (
            m4["irq_cyc"], 100.0 * m4["irq_cyc"] / tot, m4["irq_reconf"]))
        print("  I/O等待空闲  (Idle)      : %4d (%5.1f%%)  [磁盘寻道=%d, GC停顿=%d, 热节流=%d]" % (
            m4["idle_cyc"], 100.0 * m4["idle_cyc"] / tot, m4["seek"], m4["ssd_gc"], m4["thermal_throt"]))
        print("------------------------------------------------------------------")
        print("  W4 公开负载参考效能分: %d / 100  （综合提速比 p_W4 = %+.1f%%）" % (s_w4, gw4 * 100.0))
        print("  说明：W4 参考分仅用于日常调优参考，不计入最终成绩；")
        print("        最终验收将在教师端四组不同硬件工况 T1~T4 上采用相同公式统一评测。")
        diag_tips = collect_w4_diagnostics(m4)
        if diag_tips:
            print("  ------------------ 进程记账与内核计费自查提示 ------------------")
            for tip in diag_tips:
                print("  [自查提示] " + tip)
    print("==================================================================")


if __name__ == "__main__":
    main()

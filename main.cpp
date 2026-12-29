#include "common/Types.h"
#include "common/MemberConfig.h"
#include "common/KernelRuntime.h"
#include "hw_hal/hw_hal_loader.h"
#include "kernel/WorkloadLoader.h"
#include "kernel/Kernel.h"

#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>

static bool LoadBuiltinCase(int case_id, minios::WorkloadSuite& out_suite) {
    if (!minios::HwHal::IsReady()) {
        std::cerr << "[ERR] 底层硬件抽象库未加载，无法读取黑盒工作负载。" << std::endl;
        return false;
    }
    HwRawWorkload raw;
    if (!minios::HwHal::Get().load_opaque_workload(case_id, &raw)) {
        std::cerr << "[ERR] 当前硬件抽象库不支持内置测试用例编号 Case=" << case_id
                  << "（学生版仅包含练习工作负载 W4，即 Case=0）。" << std::endl;
        return false;
    }
    out_suite.config.ram_bytes = raw.ram_bytes;
    out_suite.config.page_size = raw.page_size;
    out_suite.config.num_disks = raw.num_disks;
    out_suite.config.sched_policy = (raw.sched_policy == 0) ? minios::POLICY_RR : minios::POLICY_MLFQ;
    out_suite.config.page_policy = (raw.page_policy == 0) ? minios::REPL_LRU : minios::REPL_CLOCK;
    out_suite.config.disk_policy = (raw.disk_policy == 0) ? minios::DISK_SCAN : minios::DISK_SSTF;
    out_suite.config.enable_deadlock_recovery = true;
    out_suite.programs.clear();
    for (int i = 0; i < raw.proc_count; ++i) {
        minios::ProgramSpec ps;
        ps.name = raw.procs[i].name;
        ps.arrival_tick = raw.procs[i].arrival_tick;
        ps.priority_hint = raw.procs[i].priority_hint;
        for (int j = 0; j < raw.procs[i].instr_count; ++j) {
            ps.code.push_back(minios::Instruction(
                static_cast<minios::OpCode>(raw.procs[i].code[j].op),
                raw.procs[i].code[j].arg1,
                raw.procs[i].code[j].arg2
            ));
        }
        out_suite.programs.push_back(ps);
    }
    return true;
}

static void PrintMetrics(const std::string& wl_name, const minios::BenchmarkMetrics& m) {
    std::cout << "================ WORKLOAD SUMMARY ================" << std::endl;
    std::cout << "[BENCH] Workload=" << wl_name << std::endl;
    std::cout << "[BENCH] TotalTicks=" << m.total_ticks
              << " CompletedProcs=" << m.completed_procs
              << " AvgTurnaround=" << std::fixed << std::setprecision(2) << m.avg_turnaround
              << " MaxWeightedTurnaround=" << std::fixed << std::setprecision(2) << m.max_weighted_turnaround << std::endl;
    std::cout << "[BENCH] MemAccesses=" << m.mem_accesses
              << " PageFaults=" << m.page_faults
              << " FaultRate=" << std::fixed << std::setprecision(1) << m.fault_rate_pct << "%"
              << " SwapOut=" << m.swap_outs
              << " SwapIn=" << m.swap_ins << std::endl;
    std::cout << "[BENCH] TotalDiskSeek=" << m.total_disk_seek
              << " DeadlocksDetected=" << m.deadlocks_detected
              << " DeadlocksRecovered=" << m.deadlocks_recovered << std::endl;
    std::cout << "[BENCH] CycleBreakdown: ExecCycles=" << m.exec_cycles
              << " MemStallCycles=" << m.mem_stall_cycles
              << " IrqCycles=" << m.irq_cycles
              << " IdleIoCycles=" << m.idle_io_cycles << std::endl;
    std::cout << "[BENCH] HwPhysics: TLBMissRate=" << std::fixed << std::setprecision(1) << m.tlb_miss_rate_pct << "%"
              << " DRAMConflicts=" << m.dram_row_conflicts
              << " SSDGcStalls=" << m.hw_ssd_gc_stalls
              << " ThermalThrottles=" << m.hw_thermal_throttles
              << " IrqOverhead=" << m.irq_overhead_cycles
              << " IrqReconfCycles=" << m.irq_reconf_cycles << std::endl;
    if (minios::HwHal::IsReady() && minios::HwHal::Get().get_audit_stats != NULL) {
        HwAuditStats au;
        minios::HwHal::Get().get_audit_stats(&au);
        std::cout << "[BENCH] HalAudit: MmuCalls=" << au.mmu_calls
                  << " MmuStall=" << au.mmu_stall_cycles
                  << " DiskCalls=" << au.disk_calls
                  << " IrqTotal=" << au.irq_total_cycles
                  << " HalTicks=" << au.hal_ticks
                  << " MinProcs=" << au.case_procs
                  << " MinMmu=" << au.case_min_mmu_calls
                  << " MinDisk=" << au.case_min_disk_calls
                  << " MinExec=" << au.case_min_exec_cycles << std::endl;
        double acct_avg = (au.acct_exited > 0)
            ? (static_cast<double>(au.acct_total_turnaround) / static_cast<double>(au.acct_exited)) : 0.0;
        std::cout << "[BENCH] HalAcct: Spawned=" << au.acct_spawned
                  << " Exited=" << au.acct_exited
                  << " AvgTat=" << std::fixed << std::setprecision(2) << acct_avg
                  << " MaxWTat=" << std::fixed << std::setprecision(2) << au.acct_max_wtat
                  << " SumSvc=" << au.acct_sum_service_ticks << std::endl;
    }
    std::cout << "[BENCH] Leaks: Frames=" << m.leaked_frames
              << " Locks=" << m.leaked_locks
              << " DiskBlocks=" << m.leaked_disk_blocks << std::endl;
    if (m.skipped_instructions > 0) {
        std::cout << "[WARN] 存在未实现指令被跳过（共跳过 " << m.skipped_instructions
                  << " 条），请补全 kernel/Kernel.cpp 及各子系统 TODO！" << std::endl;
    }
    std::cout << "==================================================" << std::endl;
}

static void RunInteractiveDebugger(minios::Kernel& kernel, minios::KernelRuntime& rt, const std::string& wl_name) {
    std::cout << "[DEBUG] Interactive mode ready. Commands: step [n] | run | show p|m|dev|i | check_dl | status | note <msg> | quit" << std::endl;
    std::string line;
    while (true) {
        std::cout << "MiniOS[t=" << kernel.GetCurrentTick() << "]> ";
        if (!std::getline(std::cin, line)) break;
        if (line.empty()) continue;

        std::istringstream iss(line);
        std::string cmd;
        iss >> cmd;
        if (cmd == "quit" || cmd == "q") break;
        else if (cmd == "step" || cmd == "s") {
            int n = 1;
            if (!(iss >> n) || n < 1) n = 1;
            for (int i = 0; i < n && !kernel.IsFinished(); ++i) kernel.StepTick();
            kernel.ShowProcess();
            rt.OnInteractiveCommand(kernel.GetCurrentTick(), line);
        } else if (cmd == "run" || cmd == "r") {
            minios::BenchmarkMetrics m = kernel.RunToCompletion(20000);
            PrintMetrics(wl_name, m);
            rt.OnWorkloadFinish(wl_name, m);
            break;
        } else if (cmd == "show") {
            std::string sub;
            iss >> sub;
            if (sub == "p") kernel.ShowProcess();
            else if (sub == "m") kernel.ShowMemory();
            else if (sub == "dev") kernel.ShowDevice();
            else if (sub == "i") kernel.ShowDisk();
            else std::cout << "[ERR] Usage: show p|m|dev|i" << std::endl;
            rt.OnInteractiveCommand(kernel.GetCurrentTick(), line);
        } else if (cmd == "check_dl") {
            kernel.CheckDeadlockNow();
            rt.OnInteractiveCommand(kernel.GetCurrentTick(), line);
        } else if (cmd == "status") {
            PrintMetrics(wl_name, kernel.CollectMetrics());
            rt.OnInteractiveCommand(kernel.GetCurrentTick(), line);
        } else if (cmd == "note") {
            std::string msg;
            std::getline(iss, msg);
            if (!msg.empty() && msg[0] == ' ') msg.erase(0, 1);
            rt.OnMilestoneNote(msg);
            std::cout << "[OK] Note saved." << std::endl;
        } else {
            std::cout << "[ERR] Unknown command. Try: step [n] | run | show p|m|dev|i | check_dl | status | quit" << std::endl;
        }
    }
}


static bool ValidateMemberIdentity(const std::string& id,
                                   const std::string& name,
                                   const std::string& role) {
    if (id == "accept_grader") return true;
    bool ok = true;
    if (id.empty() || id.size() < 6 || id == "20240000" || id == "unknown") {
        std::cerr << "[ERR] common/MemberConfig.h 中的 MINIOS_STUDENT_ID 无效或仍为默认值 (" << id << ")！" << std::endl;
        ok = false;
    }
    if (name.empty() || name == "张三" || name == "请填写本人姓名") {
        std::cerr << "[ERR] common/MemberConfig.h 中的 MINIOS_STUDENT_NAME 无效或仍为默认占位符！" << std::endl;
        ok = false;
    }
    if (role != "A" && role != "B" && role != "C" && role != "D" && role != "E") {
        std::cerr << "[ERR] common/MemberConfig.h 中的 MINIOS_MEMBER_ROLE 必须为 A~E 之一（当前: " << role << "）！" << std::endl;
        ok = false;
    }
    if (!ok) {
        std::cerr << "      请修改 common/MemberConfig.h 为本人真实学号、姓名与角色并重新编译后再运行。" << std::endl;
        return false;
    }

    // 本机历史身份防呆提醒（保存在用户主目录，重拷贝工程目录不丢失）
    const char* home = std::getenv("USERPROFILE");
    if (!home) home = std::getenv("HOME");
    if (home && home[0] != '\0') {
        std::string cache_path = std::string(home) + "/.minios_owner";
        std::ifstream fin(cache_path.c_str());
        if (fin.is_open()) {
            std::string saved;
            std::getline(fin, saved);
            size_t p1 = saved.find('|');
            if (p1 != std::string::npos) {
                std::string saved_id = saved.substr(0, p1);
                size_t p2 = saved.find('|', p1 + 1);
                std::string saved_name = (p2 != std::string::npos) ? saved.substr(p1 + 1, p2 - p1 - 1) : "";
                if (!saved_id.empty() && saved_id != id) {
                    std::cerr << "==================================================================" << std::endl;
                    std::cerr << "[WARN] 身份变更提醒：本机历史记录身份为 " << saved_id << " " << saved_name << std::endl;
                    std::cerr << "       但当前工程 MemberConfig.h 配置为 " << id << " " << name << " (角色 " << role << ")！" << std::endl;
                    std::cerr << "       若您刚拷贝了队友代码，请先改回本人信息并重新编译，避免日志记错人！" << std::endl;
                    std::cerr << "==================================================================" << std::endl;
                }
            }
        } else {
            std::ofstream fout(cache_path.c_str());
            if (fout.is_open()) {
                fout << id << "|" << name << "|" << role << "\n";
            }
        }
    }
    return true;
}

int main(int argc, char* argv[]) {
    std::string workload_path = "";
    int case_id = -1;
    std::string member_id = MINIOS_STUDENT_ID;
    std::string member_name = MINIOS_STUDENT_NAME;
    std::string member_role = MINIOS_MEMBER_ROLE;
    std::string trigger_src = "manual";
    bool interactive = false;
    bool verbose = false;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if ((arg == "--workload" || arg == "-w") && i + 1 < argc) {
            workload_path = argv[++i];
        } else if ((arg == "--case" || arg == "-c") && i + 1 < argc) {
            case_id = std::atoi(argv[++i]);
        } else if ((arg == "--member" || arg == "-m") && i + 1 < argc) {
            member_id = argv[++i];
        } else if (arg == "--trigger" && i + 1 < argc) {
            trigger_src = argv[++i];
        } else if (arg == "--interactive" || arg == "-i") {
            interactive = true;
        } else if (arg == "--verbose" || arg == "-v") {
            verbose = true;
        }
    }

    if (!ValidateMemberIdentity(member_id, member_name, member_role)) return 1;

    if (workload_path.empty() && case_id < 0) {
        std::cout << "========================================================" << std::endl;
        std::cout << "   MiniOS 硬件感知微型模拟操作系统                 " << std::endl;
        std::cout << "   成员: " << member_id << " " << member_name << " (角色 " << member_role << ")" << std::endl;
        std::cout << "========================================================" << std::endl;
        std::cout << "请选择要运行的工作负载：" << std::endl;
        std::cout << "  1. W1: workloads/w1_lifecycle_ipc.wk  (进程生命周期、fork/wait 与死锁)" << std::endl;
        std::cout << "  2. W2: workloads/w2_vm_swap.wk        (虚拟内存缺页中断、置换与对换)" << std::endl;
        std::cout << "  3. W3: workloads/w3_dev_disk.wk       (设备分配、磁盘调度与空闲块位示图)" << std::endl;
        std::cout << "  4. W4: 黑盒综合练习工作负载            (用于性能优化与无评分基线对比)" << std::endl;
        std::cout << "  5. 自定义工作负载路径（进入交互式单步调试）" << std::endl;
        std::cout << "请输入选项 [1-5]: ";

        int choice = 1;
        if (!(std::cin >> choice)) return 0;
        std::string dummy;
        std::getline(std::cin, dummy);

        if (choice == 1) workload_path = "workloads/w1_lifecycle_ipc.wk";
        else if (choice == 2) workload_path = "workloads/w2_vm_swap.wk";
        else if (choice == 3) workload_path = "workloads/w3_dev_disk.wk";
        else if (choice == 4) case_id = HW_CASE_W4;
        else {
            std::cout << "请输入工作负载路径: ";
            std::getline(std::cin, workload_path);
            interactive = true;
        }

        if (!interactive) {
            std::cout << "运行模式 (0=自动运行至结束, 1=交互式单步调试): ";
            int mode_in = 0;
            if (std::cin >> mode_in && mode_in == 1) interactive = true;
            std::getline(std::cin, dummy);
        }
    }

    minios::WorkloadSuite suite;
    std::string wl_label = workload_path;
    if (case_id >= 0) {
        if (!LoadBuiltinCase(case_id, suite)) return 1;
        if (case_id == 0) {
            wl_label = "W4_practice";
        } else {
            std::ostringstream oss;
            oss << "T" << case_id << "_eval";
            wl_label = oss.str();
        }
    } else {
        if (!minios::WorkloadLoader::LoadFromFile(workload_path, suite)) return 1;
    }

    std::string build_ts = std::string(__DATE__) + " " + std::string(__TIME__);
    minios::KernelRuntime runtime(member_id, member_name, member_role, build_ts);
    runtime.OnBoot(interactive ? "interactive" : "benchmark", wl_label, trigger_src);

    minios::Kernel kernel(suite.config, verbose);
    kernel.LoadPrograms(suite.programs);

    if (interactive) {
        RunInteractiveDebugger(kernel, runtime, wl_label);
    } else {
        minios::BenchmarkMetrics m = kernel.RunToCompletion(20000);
        PrintMetrics(wl_label, m);
        runtime.OnWorkloadFinish(wl_label, m);
    }

    runtime.OnShutdown(kernel.GetCurrentTick());
    return 0;
}

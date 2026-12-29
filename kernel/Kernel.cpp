#include "Kernel.h"
#include "../hw_hal/hw_hal_loader.h"
#include <iostream>

namespace minios {

Kernel::Kernel(const SystemConfig& cfg, bool verbose)
    : config_(cfg),
      verbose_(verbose),
      current_tick_(0),
      deadlocks_detected_(0),
      deadlocks_recovered_(0),
      skipped_instructions_(0),
      mem_stall_cycles_(0),
      irq_stall_cycles_(0),
      exec_cycles_(0),
      mem_stall_total_(0),
      irq_cycles_total_(0),
      idle_io_cycles_(0),
      proc_mgr_(NULL),
      mem_mgr_(NULL),
      dev_mgr_(NULL),
      disk_mgr_(NULL) {
    proc_mgr_ = new ProcessManager(cfg.sched_policy, this);
    mem_mgr_  = new MemoryManager(cfg.ram_bytes, cfg.page_size, cfg.page_policy);
    dev_mgr_  = new DeviceManager(this);
    disk_mgr_ = new DiskManager(cfg.num_disks, cfg.disk_policy, this);
    if (HwHal::IsReady()) {
        HwHal::Get().mmu_reset();
        HwHal::Get().disk_reset(cfg.num_disks);
        HwHal::Get().irq_reset();
        // 初始默认配置：硬件 ASID 标记与 APIC 中断合并均处于关闭状态
        // 提示：可先通过 probe/hw_probe_demo.cpp 探测底层硬件特性后再决定是否启用
        HwHal::Get().mmu_enable_asid(0);
        HwHal::Get().irq_set_coalesce(0);
    }

}

Kernel::~Kernel() {
    delete disk_mgr_;
    delete dev_mgr_;
    delete mem_mgr_;
    delete proc_mgr_;
}

void Kernel::OnHardwareIrqCycles(int cycles) {
    if (cycles > 0) irq_stall_cycles_ += cycles;
}

void Kernel::OnProcessTerminated(int pid) {
    // 系统进程退出记账与资源回收（内存、设备锁、磁盘队列）
    if (pid > 1 && HwHal::IsReady() && HwHal::Get().acct_proc_exit) {
        PCB* p = proc_mgr_ ? proc_mgr_->GetPCB(pid) : NULL;
        HwHal::Get().acct_proc_exit(pid, p ? p->GetServiceTicks() : 1);
    }
    mem_mgr_->FreeProcessMemory(pid);
    dev_mgr_->ReleaseAllForProcess(pid);
    disk_mgr_->RemoveProcessFromAllDisks(pid);
}

void Kernel::OnProcessBlocked(int pid, ProcessState reason) {
    if (proc_mgr_->GetRunningPid() == pid) {
        proc_mgr_->BlockCurrentProcess(reason);
    }
}

void Kernel::OnProcessWakeup(int pid, bool io_boost) {
    proc_mgr_->WakeupProcess(pid, io_boost);
}

void Kernel::OnSwapInComplete(int pid, int page_no, bool is_write) {
    // [TODO - 成员A（组长）] 缺页换入完成中断回调：
    // 1. 调用 mem_mgr_->CompleteSwapIn(pid, page_no, is_write) 完成物理页框映射；
    // 2. 调用 proc_mgr_->WakeupProcess(pid, true) 唤醒进程以重执原 LOAD/STORE 指令。
    (void)pid;
    (void)page_no;
    (void)is_write;
}

void Kernel::LoadPrograms(const std::vector<ProgramSpec>& progs) {
    pending_programs_ = progs;
    spawned_flags_.assign(progs.size(), false);
}

void Kernel::AdmitArrivals() {
    for (size_t i = 0; i < pending_programs_.size(); ++i) {
        if (!spawned_flags_[i] && pending_programs_[i].arrival_tick <= current_tick_) {
            proc_mgr_->SpawnProgram(pending_programs_[i], current_tick_);
            spawned_flags_[i] = true;
        }
    }
}

bool Kernel::IsFinished() const {
    for (size_t i = 0; i < spawned_flags_.size(); ++i) {
        if (!spawned_flags_[i]) return false;
    }
    if (proc_mgr_->GetUserProcessCount() > 0) return false;
    if (dev_mgr_->HasActiveDevices()) return false;
    if (disk_mgr_->HasActiveDiskIO()) return false;
    return true;
}

void Kernel::ExecuteOneCpuCycle() {
    int pid = proc_mgr_->GetRunningPid();
    if (pid <= 1) return;
    PCB* pcb = proc_mgr_->GetPCB(pid);
    if (!pcb || pcb->GetState() != STATE_RUNNING) return;

    if (!pcb->HasMoreInstructions()) {
        proc_mgr_->ExitCurrent(current_tick_);
        return;
    }

    const Instruction& ins = pcb->CurrentInstruction();
    // [TODO - 成员A（组长）] 完善 13 条指令集（ISA）微内核分发与缺页异常处理与指令重执机制：
    // 已提供 OP_COMPUTE 与 OP_EXIT 基础示例，请补全 OP_LOAD/OP_STORE（缺页时 PC 不递增并触发 RequestSwapIn）、
    // OP_DEV_REQ、OP_DISK_R、OP_DISK_W、OP_BLK_ALLOC、OP_BLK_FREE、OP_LOCK、OP_UNLOCK、OP_FORK、OP_WAIT。
    switch (ins.op) {
        case OP_COMPUTE: {
            if (pcb->GetComputeLeft() < 0) {
                pcb->SetComputeLeft(ins.arg1 > 0 ? ins.arg1 : 1);
            }
            pcb->SetComputeLeft(pcb->GetComputeLeft() - 1);
            if (pcb->GetComputeLeft() <= 0) {
                pcb->AdvancePC();
            }
            break;
        }
        case OP_EXIT: {
            pcb->AdvancePC();
            proc_mgr_->ExitCurrent(current_tick_);
            break;
        }
        default: {
            skipped_instructions_++;
            // 初始框架默认跳过未实现指令以保证初始框架可运行，请替换为真实跨模块调用！
            pcb->AdvancePC();
            break;
        }
    }
    // 消耗当前运行进程 1 个 CPU 调度时间片并驱动老化与轮转
    proc_mgr_->OnClockTick(current_tick_);
}

void Kernel::CheckAndRecoverDeadlock() {
    // [TODO - 成员A（组长）] 周期性死锁检测与自动恢复：
    // 调用 dev_mgr_->DetectDeadlock(cycle)；若存在死锁环路，则递增 deadlocks_detected_，
    // 选择环路中最大 PID 作为待终止进程调用 proc_mgr_->ForceAbortProcess(victim, current_tick_) 并递增 deadlocks_recovered_。
}

void Kernel::CheckDeadlockNow() {
    std::vector<int> cycle;
    if (dev_mgr_->DetectDeadlock(cycle)) {
        std::cout << "[DEADLOCK] Cycle detected.\n";
    } else {
        std::cout << "[DEADLOCK] No deadlock.\n";
    }
}

void Kernel::StepTick() {
    AdmitArrivals();
    disk_mgr_->StepDisks();
    dev_mgr_->StepDevices();

    // 统一物理时钟推进：APIC 中断抢占 > TLB/DRAM 访存停顿 > 有效指令执行 > I/O 等待空闲
    if (irq_stall_cycles_ > 0) {
        irq_stall_cycles_--;
        irq_cycles_total_++;
    } else if (mem_stall_cycles_ > 0) {
        mem_stall_cycles_--;
        mem_stall_total_++;
        if (proc_mgr_->GetRunningPid() > 1) {
            proc_mgr_->OnClockTick(current_tick_);
        }
    } else {
        if (proc_mgr_->GetRunningPid() > 1) {
            exec_cycles_++;
            ExecuteOneCpuCycle();
        } else {
            idle_io_cycles_++;
        }
    }

    if ((proc_mgr_->GetRunningPid() == 1 && proc_mgr_->GetUserProcessCount() > 0 &&
         !disk_mgr_->HasActiveDiskIO() && !dev_mgr_->HasActiveDevices() &&
         irq_stall_cycles_ == 0 && mem_stall_cycles_ == 0) ||
        (current_tick_ > 0 && current_tick_ % 16 == 0)) {
        CheckAndRecoverDeadlock();
    }

    if (HwHal::IsReady() && HwHal::Get().on_tick) {
        HwHal::Get().on_tick(current_tick_, disk_mgr_->IsDiskBusy(1) ? 1 : 0);
    }
    current_tick_++;
}

BenchmarkMetrics Kernel::RunToCompletion(int max_ticks) {
    while (!IsFinished() && current_tick_ < max_ticks) {
        StepTick();
    }
    return CollectMetrics();
}

BenchmarkMetrics Kernel::CollectMetrics() const {
    BenchmarkMetrics m;
    m.total_ticks         = current_tick_;
    m.completed_procs     = proc_mgr_->GetCompletedCount();
    m.avg_turnaround      = proc_mgr_->GetAverageTurnaround();
    m.max_weighted_turnaround = proc_mgr_->GetMaxWeightedTurnaround();
    m.mem_accesses        = mem_mgr_->GetAccessCount();
    m.page_faults         = mem_mgr_->GetPageFaultCount();
    m.fault_rate_pct      = mem_mgr_->GetFaultRate();
    m.swap_outs           = mem_mgr_->GetSwapOutCount();
    m.swap_ins            = mem_mgr_->GetSwapInCount();
    m.total_disk_seek     = disk_mgr_->GetTotalSeekAllDisks();
    m.deadlocks_detected  = deadlocks_detected_;
    m.deadlocks_recovered = deadlocks_recovered_;
    m.leaked_frames       = mem_mgr_->CountUsedFrames();
    m.leaked_locks        = dev_mgr_->CountHeldLocks();
    m.leaked_disk_blocks  = disk_mgr_->CountUsedBlocksAllDisks();
    m.skipped_instructions = skipped_instructions_;
    m.exec_cycles = exec_cycles_;
    m.mem_stall_cycles = mem_stall_total_;
    m.irq_cycles = irq_cycles_total_;
    m.idle_io_cycles = idle_io_cycles_;
    if (HwHal::IsReady()) {
        HwMmuStats ms; HwHal::Get().mmu_get_stats(&ms);
        m.tlb_hits = ms.tlb_hits; m.tlb_misses = ms.tlb_misses;
        long long ttot = ms.tlb_hits + ms.tlb_misses;
        m.tlb_miss_rate_pct = (ttot > 0) ? (100.0 * ms.tlb_misses / ttot) : 0.0;
        m.dram_row_conflicts = ms.dram_row_conflicts;
        m.hw_mem_cycles = ms.total_mem_cycles;
        long long dio = 0, gc = 0, th = 0;
        for (int d = 0; d < config_.num_disks; ++d) {
            HwDiskStats ds; HwHal::Get().disk_get_stats(d, &ds);
            dio += ds.total_io_cycles; gc += ds.total_gc_stalls; th += ds.total_thermal_throttles;
        }
        m.hw_disk_io_cycles = dio; m.hw_ssd_gc_stalls = gc; m.hw_thermal_throttles = th;
        HwIrqStats is; HwHal::Get().irq_get_stats(&is);
        m.irq_overhead_cycles = is.total_irq_overhead_cycles;
        m.irq_coalesced = is.total_irqs_coalesced;
        m.irq_reconf_cycles = is.total_reconf_cycles;
    }
    return m;
}

} // namespace minios

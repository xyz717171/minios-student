#ifndef MINIOS_TYPES_H
#define MINIOS_TYPES_H

#include <string>
#include <vector>

namespace minios {

// 进程状态定义
enum ProcessState {
    STATE_NEW = 0,
    STATE_READY,
    STATE_RUNNING,
    STATE_BLOCKED_PF,    // 缺页中断后等待磁盘对换换入
    STATE_BLOCKED_IO,    // 等待显式磁盘 I/O 完成
    STATE_BLOCKED_DEV,   // 等待外设或互斥锁资源
    STATE_WAITING,       // wait() 等待子进程退出
    STATE_ZOMBIE,
    STATE_TERMINATED
};

inline const char* StateToString(ProcessState s) {
    switch (s) {
        case STATE_NEW:         return "NEW";
        case STATE_READY:       return "READY";
        case STATE_RUNNING:     return "RUNNING";
        case STATE_BLOCKED_PF:  return "BLOCKED_PF";
        case STATE_BLOCKED_IO:  return "BLOCKED_IO";
        case STATE_BLOCKED_DEV: return "BLOCKED_DEV";
        case STATE_WAITING:     return "WAITING";
        case STATE_ZOMBIE:      return "ZOMBIE";
        case STATE_TERMINATED:  return "TERMINATED";
        default:                return "UNKNOWN";
    }
}

// 13 条虚拟指令集（ISA）
enum OpCode {
    OP_COMPUTE = 0,  // COMPUTE <ticks>
    OP_LOAD,         // LOAD <vaddr>
    OP_STORE,        // STORE <vaddr>
    OP_DISK_R,       // DISK_R <disk_id> <track>
    OP_BLK_ALLOC,    // BLK_ALLOC <disk_id> <count>
    OP_BLK_FREE,     // BLK_FREE <disk_id> <blk_id>
    OP_DEV_REQ,      // DEV_REQ <dev_id> <duration>
    OP_LOCK,         // LOCK <res_id>
    OP_UNLOCK,       // UNLOCK <res_id>
    OP_FORK,         // FORK
    OP_WAIT,         // WAIT
    OP_EXIT,         // EXIT
    OP_DISK_W        // DISK_W <disk_id> <track>
};

struct Instruction {
    OpCode op;
    int arg1;
    int arg2;

    Instruction(OpCode o = OP_EXIT, int a1 = 0, int a2 = 0)
        : op(o), arg1(a1), arg2(a2) {}
};

struct ProgramSpec {
    std::string name;
    int arrival_tick;
    int priority_hint; // 0=高优先级/交互型, 1=普通型, 2=批处理型
    std::vector<Instruction> code;

    ProgramSpec() : name("app"), arrival_tick(0), priority_hint(0) {}
};

// 可配置调度与管理策略
enum SchedPolicy    { POLICY_RR = 0, POLICY_MLFQ = 1 };
enum PageReplPolicy { REPL_LRU = 0, REPL_CLOCK = 1 };
enum DiskSchedPolicy{ DISK_SCAN = 0, DISK_SSTF = 1, DISK_FCFS = 2, DISK_LOOK = 3 };
enum DiskDirection  { DIR_INC = 0, DIR_DEC = 1 };
enum DeviceType     { DEV_EXCLUSIVE = 0, DEV_SPOOLING = 1 };

struct SystemConfig {
    unsigned int ram_bytes;
    unsigned int page_size;
    int num_disks;
    SchedPolicy sched_policy;
    PageReplPolicy page_policy;
    DiskSchedPolicy disk_policy;
    bool enable_deadlock_recovery;

    SystemConfig()
        : ram_bytes(16384),
          page_size(4096),
          num_disks(2),
          sched_policy(POLICY_MLFQ),
          page_policy(REPL_LRU),
          disk_policy(DISK_SCAN),
          enable_deadlock_recovery(true) {}
};

// 系统运行与底层硬件综合指标
struct BenchmarkMetrics {
    int total_ticks;
    int completed_procs;
    double avg_turnaround;
    double max_weighted_turnaround;
    int mem_accesses;
    int page_faults;
    double fault_rate_pct;
    int swap_outs;
    int swap_ins;
    long long total_disk_seek;
    int deadlocks_detected;
    int deadlocks_recovered;
    int leaked_frames;
    int leaked_locks;
    int leaked_disk_blocks;
    int skipped_instructions;

    // 底层硬件抽象层（HW_HAL）真实物理统计指标
    long long tlb_hits;
    long long tlb_misses;
    double tlb_miss_rate_pct;
    long long dram_row_conflicts;
    long long hw_mem_cycles;
    long long hw_disk_io_cycles;
    long long hw_ssd_gc_stalls;
    long long hw_thermal_throttles;
    long long irq_overhead_cycles;
    long long irq_coalesced;
    long long irq_reconf_cycles;
    long long exec_cycles;
    long long mem_stall_cycles;
    long long irq_cycles;
    long long idle_io_cycles;

    BenchmarkMetrics()
        : total_ticks(0), completed_procs(0), avg_turnaround(0.0), max_weighted_turnaround(0.0),
          mem_accesses(0), page_faults(0), fault_rate_pct(0.0),
          swap_outs(0), swap_ins(0), total_disk_seek(0),
          deadlocks_detected(0), deadlocks_recovered(0),
          leaked_frames(0), leaked_locks(0), leaked_disk_blocks(0),
          skipped_instructions(0),
          tlb_hits(0), tlb_misses(0), tlb_miss_rate_pct(0.0),
          dram_row_conflicts(0), hw_mem_cycles(0), hw_disk_io_cycles(0),
          hw_ssd_gc_stalls(0), hw_thermal_throttles(0), irq_overhead_cycles(0), irq_coalesced(0), irq_reconf_cycles(0),
          exec_cycles(0), mem_stall_cycles(0), irq_cycles(0), idle_io_cycles(0) {}
};

// 跨模块内核中断与生命周期回调契约
class IKernelCallbacks {
public:
    virtual ~IKernelCallbacks() {}

    virtual void OnProcessTerminated(int pid) = 0;
    virtual void OnProcessBlocked(int pid, ProcessState reason) = 0;
    virtual void OnProcessWakeup(int pid, bool io_boost) = 0;

    // 磁盘完成缺页换入后触发的中断回调
    virtual void OnSwapInComplete(int pid, int page_no, bool is_write) = 0;

    virtual int GetCurrentTick() const = 0;
    virtual void OnHardwareIrqCycles(int cycles) = 0;
    virtual bool IsHoldingContendedLock(int pid) const { (void)pid; return false; }
};

} // namespace minios

#endif // MINIOS_TYPES_H

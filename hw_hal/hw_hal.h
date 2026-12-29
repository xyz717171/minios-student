#ifndef MINIOS_HW_HAL_H
#define MINIOS_HW_HAL_H

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * MiniOS 底层硬件抽象层（Pure C-ABI）
 * 说明：本头文件仅使用标准 C 固定宽度结构与函数签名，配合动态加载器
 * （hw_hal_loader.h），完全兼容 Windows 10/11 下的 Dev-C++ 5.11/6.3、
 * MinGW-w64 与 Visual Studio（64位与32位自动适配）。
 * ============================================================================ */

#define HW_HAL_ABI_VERSION  202602

/* 硬件库内置综合工作负载编号 */
#define HW_CASE_W4          0   /* 学生练习用黑盒综合工作负载 W4（无明文脚本） */
#define HW_CASE_T1          1   /* 教师验收测试用例 T1 */
#define HW_CASE_T2          2   /* 教师验收测试用例 T2 */
#define HW_CASE_T3          3   /* 教师验收测试用例 T3 */
#define HW_CASE_T4          4   /* 教师验收测试用例 T4 */

typedef struct HwMmuStats {
    long long tlb_hits;
    long long tlb_misses;
    long long tlb_flushes;
    long long dram_row_hits;
    long long dram_row_conflicts;
    long long total_mem_cycles;
} HwMmuStats;

typedef struct HwDiskStats {
    long long total_ops;
    long long total_seek_dist;
    long long total_rot_cycles;
    long long total_xfer_cycles;
    long long total_gc_stalls;
    long long total_thermal_throttles;
    long long total_io_cycles;
} HwDiskStats;

typedef struct HwIrqStats {
    long long total_irqs_delivered;
    long long total_irqs_coalesced;
    long long total_irq_overhead_cycles;
    long long total_reconf_cycles;
} HwIrqStats;

typedef struct HwRawInstr {
    int op;
    int arg1;
    int arg2;
} HwRawInstr;

typedef struct HwRawProc {
    char name[32];
    int arrival_tick;
    int priority_hint;
    int instr_count;
    HwRawInstr code[64];
} HwRawProc;

typedef struct HwRawWorkload {
    unsigned int ram_bytes;
    unsigned int page_size;
    int num_disks;
    int sched_policy;
    int page_policy;
    int disk_policy;
    int proc_count;
    HwRawProc procs[20];
} HwRawWorkload;

typedef int  (*pfn_hw_get_abi_version)(void);
typedef int  (*pfn_hw_has_teacher_regimes)(void);

typedef void (*pfn_hw_mmu_reset)(void);
typedef void (*pfn_hw_mmu_enable_asid)(int enable);
typedef void (*pfn_hw_mmu_on_context_switch)(int new_pid);
typedef int  (*pfn_hw_mmu_access)(int pid, int page_no, int frame_id, int is_write);
typedef void (*pfn_hw_mmu_get_stats)(HwMmuStats* out_stats);

typedef void (*pfn_hw_disk_reset)(int num_disks);
typedef int  (*pfn_hw_disk_calc_service_cycles)(int disk_id, int from_track, int to_track, int is_write, int queue_depth);
typedef void (*pfn_hw_disk_get_stats)(int disk_id, HwDiskStats* out_stats);

typedef void (*pfn_hw_irq_reset)(void);
typedef void (*pfn_hw_irq_set_coalesce)(int window_cycles);
typedef int  (*pfn_hw_irq_set_coalesce_ex)(int window_cycles, int current_tick);
typedef int  (*pfn_hw_irq_on_io_complete)(int current_cycle);
typedef void (*pfn_hw_irq_get_stats)(HwIrqStats* out_stats);

typedef void (*pfn_hw_on_tick)(int current_tick, int ssd_busy);

typedef int  (*pfn_hw_load_opaque_workload)(int case_id, HwRawWorkload* out_wl);

typedef int  (*pfn_hw_probe_mem_step)(int pid, int page_no, int frame_id, int is_write);
typedef int  (*pfn_hw_probe_disk_step)(int disk_id, int from_track, int to_track, int is_write, int queue_depth);
typedef int  (*pfn_hw_probe_irq_burst)(int burst_count, int coalesce_window);
typedef void (*pfn_hw_rt_sign)(const char* canonical, char* out_hex16);

typedef struct {
    long long mmu_calls;
    long long mmu_stall_cycles;
    long long disk_calls;
    long long irq_total_cycles;
    long long hal_ticks;
    int       case_procs;
    int       case_min_mmu_calls;
    int       case_min_disk_calls;
    int       case_min_exec_cycles;
    /* 系统进程记账汇总（Process Accounting） */
    int       acct_spawned;
    int       acct_exited;
    long long acct_total_turnaround;
    long long acct_sum_service_ticks;
    double    acct_max_wtat;
} HwAuditStats;

typedef void (*pfn_hw_get_audit_stats)(HwAuditStats* out_stats);
/* 系统进程生命周期记账接口（Process Accounting） */
typedef void (*pfn_hw_acct_proc_spawn)(int pid, int priority_hint);
typedef void (*pfn_hw_acct_proc_exit)(int pid, int service_ticks);


#ifdef __cplusplus
}
#endif

#endif /* MINIOS_HW_HAL_H */

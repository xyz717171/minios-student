#ifndef MINIOS_KERNEL_H
#define MINIOS_KERNEL_H

#include "../common/Types.h"
#include "../proc/ProcessManager.h"
#include "../mem/MemoryManager.h"
#include "../dev/DeviceManager.h"
#include "../disk/DiskManager.h"
#include "WorkloadLoader.h"
#include <string>
#include <vector>

namespace minios {

class Kernel : public IKernelCallbacks {
public:
    explicit Kernel(const SystemConfig& cfg, bool verbose = false);
    ~Kernel();

    // IKernelCallbacks
    virtual void OnProcessTerminated(int pid);
    virtual void OnProcessBlocked(int pid, ProcessState reason);
    virtual void OnProcessWakeup(int pid, bool io_boost);
    virtual void OnSwapInComplete(int pid, int page_no, bool is_write);
    virtual int GetCurrentTick() const { return current_tick_; }
    virtual void OnHardwareIrqCycles(int cycles);

    void LoadPrograms(const std::vector<ProgramSpec>& progs);
    bool IsFinished() const;

    // Advance virtual hardware + CPU + Interrupts by 1 tick
    void StepTick();
    BenchmarkMetrics RunToCompletion(int max_ticks = 20000);
    BenchmarkMetrics CollectMetrics() const;

    void ShowProcess() const { proc_mgr_->PrintProcessSnapshot(current_tick_); }
    void ShowMemory()  const { mem_mgr_->PrintMemorySnapshot(); }
    void ShowDevice()  const { dev_mgr_->PrintDeviceSnapshot(); }
    void ShowDisk()    const { disk_mgr_->PrintDiskSnapshot(); }
    void CheckDeadlockNow();

private:
    SystemConfig config_;
    bool verbose_;
    int current_tick_;
    int deadlocks_detected_;
    int deadlocks_recovered_;
    int skipped_instructions_;
    int mem_stall_cycles_;
    int irq_stall_cycles_;
    long long exec_cycles_;
    long long mem_stall_total_;
    long long irq_cycles_total_;
    long long idle_io_cycles_;

    std::vector<ProgramSpec> pending_programs_;
    std::vector<bool> spawned_flags_;

    ProcessManager* proc_mgr_;
    MemoryManager* mem_mgr_;
    DeviceManager* dev_mgr_;
    DiskManager* disk_mgr_;

    void AdmitArrivals();
    void ExecuteOneCpuCycle();
    void CheckAndRecoverDeadlock();
};

} // namespace minios

#endif // MINIOS_KERNEL_H

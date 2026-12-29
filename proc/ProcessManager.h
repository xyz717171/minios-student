#ifndef MINIOS_PROCESS_MANAGER_H
#define MINIOS_PROCESS_MANAGER_H

#include "PCB.h"
#include "../common/Types.h"
#include <list>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace minios {

class ProcessManager {
public:
    static const int NUM_MLFQ_LEVELS = 3;
    static const int AGE_THRESHOLD = 10;

    ProcessManager(SchedPolicy policy, IKernelCallbacks* callbacks);
    ~ProcessManager();

    int SpawnProgram(const ProgramSpec& spec, int current_tick);
    int ForkCurrent(int current_tick);
    bool WaitCurrent();
    bool ExitCurrent(int current_tick);
    bool ForceAbortProcess(int pid, int current_tick); // Used for deadlock recovery

    void OnClockTick(int current_tick);
    void BlockCurrentProcess(ProcessState reason);
    void WakeupProcess(int pid, bool io_boost);

    int GetRunningPid() const { return running_pid_; }
    PCB* GetPCB(int pid) const;
    int GetUserProcessCount() const; // Excludes init (PID=1)
    int GetCompletedCount() const { return completed_count_; }
    double GetAverageTurnaround() const;
    double GetMaxWeightedTurnaround() const { return max_weighted_turnaround_; }
    void PrintProcessSnapshot(int current_tick) const;

private:
    SchedPolicy policy_;
    IKernelCallbacks* callbacks_;
    int running_pid_;
    int next_pid_;
    int completed_count_;
    long long total_turnaround_;
    double max_weighted_turnaround_;

    std::map<int, PCB*> pcb_table_;
    std::set<int> accounted_pids_;
    std::list<int> ready_queues_[NUM_MLFQ_LEVELS];

    int GetQuantumForLevel(int level) const;
    void EnqueueReady(int pid, int level);
    void RemoveFromReadyQueues(int pid);
    void DispatchNext();
    void ApplyAging(int current_tick);
    void RecordProcessCompletion(const PCB* pcb, int current_tick);
    void CascadeTerminate(int pid, int current_tick);
    int FindZombieChild(const PCB* parent) const;
};

} // namespace minios

#endif // MINIOS_PROCESS_MANAGER_H

#include "ProcessManager.h"
#include "../hw_hal/hw_hal_loader.h"
#include <iostream>
#include <iomanip>

namespace minios {

ProcessManager::ProcessManager(SchedPolicy policy, IKernelCallbacks* callbacks)
    : policy_(policy),
      callbacks_(callbacks),
      running_pid_(1),
      next_pid_(2),
      completed_count_(0),
      total_turnaround_(0),
      max_weighted_turnaround_(0.0) {
    std::vector<Instruction> init_code;
    PCB* init = new PCB(1, 0, "init", 0, init_code, 0);
    init->SetState(STATE_RUNNING);
    pcb_table_[1] = init;
}

ProcessManager::~ProcessManager() {
    for (std::map<int, PCB*>::iterator it = pcb_table_.begin(); it != pcb_table_.end(); ++it) {
        delete it->second;
    }
    pcb_table_.clear();
}

int ProcessManager::GetQuantumForLevel(int level) const {
    if (policy_ == POLICY_RR) return 2;
    if (level == 0) return 2;
    if (level == 1) return 4;
    return 8;
}

void ProcessManager::EnqueueReady(int pid, int level) {
    if (pid <= 1) return;
    if (policy_ == POLICY_RR) level = 0;
    if (level < 0) level = 0;
    if (level >= NUM_MLFQ_LEVELS) level = NUM_MLFQ_LEVELS - 1;
    PCB* pcb = GetPCB(pid);
    if (!pcb || pcb->GetState() == STATE_TERMINATED || pcb->GetState() == STATE_ZOMBIE) return;
    RemoveFromReadyQueues(pid);
    pcb->SetState(STATE_READY);
    pcb->SetPriorityLevel(level);
    pcb->SetQuantumRemaining(GetQuantumForLevel(level));
    ready_queues_[level].push_back(pid);
}

void ProcessManager::RemoveFromReadyQueues(int pid) {
    for (int i = 0; i < NUM_MLFQ_LEVELS; ++i) {
        ready_queues_[i].remove(pid);
    }
}

void ProcessManager::DispatchNext() {
    for (int lvl = 0; lvl < NUM_MLFQ_LEVELS; ++lvl) {
        while (!ready_queues_[lvl].empty()) {
            int pid = ready_queues_[lvl].front();
            ready_queues_[lvl].pop_front();
            PCB* pcb = GetPCB(pid);
            if (pcb && pcb->GetState() == STATE_READY) {
                pcb->SetState(STATE_RUNNING);
                pcb->SetQuantumRemaining(GetQuantumForLevel(pcb->GetPriorityLevel()));
                running_pid_ = pid;
        if (HwHal::IsReady()) HwHal::Get().mmu_on_context_switch(running_pid_);
                return;
            }
        }
    }
    running_pid_ = 1;
    PCB* init = GetPCB(1);
    if (init) init->SetState(STATE_RUNNING);
}

int ProcessManager::SpawnProgram(const ProgramSpec& spec, int current_tick) {
    int pid = next_pid_++;
    PCB* pcb = new PCB(pid, 1, spec.name, current_tick, spec.code, 0);
    pcb->SetLastReadyTick(current_tick);
    pcb_table_[pid] = pcb;
    PCB* init = GetPCB(1);
    if (init) init->AddChild(pid);
    int init_lvl = (policy_ == POLICY_MLFQ && spec.priority_hint >= 0 && spec.priority_hint < NUM_MLFQ_LEVELS)
                   ? spec.priority_hint : 0;
    EnqueueReady(pid, init_lvl);
    if (running_pid_ == 1) {
        DispatchNext();
    }
    return pid;
}

int ProcessManager::ForkCurrent(int current_tick) {
    // [TODO - 成员B] 实现 FORK 系统调用语义：
    // 1. 若当前运行进程为 init (PID==1) 或不存在，返回 -1。
    // 2. 分配新子进程 PID，复制父进程的指令段 GetCode() 与下一条指令位置 (GetPC() + 1) 作为子进程起始 PC。
    // 3. 建立父子关系（parent->AddChild(child_pid)），将子进程加入最高优先级就绪队列（level 0）并返回子进程 PID。
    (void)current_tick;
    return -1;
}

int ProcessManager::FindZombieChild(const PCB* parent) const {
    if (!parent) return -1;
    const std::vector<int>& ch = parent->GetChildren();
    for (size_t i = 0; i < ch.size(); ++i) {
        PCB* c = GetPCB(ch[i]);
        if (c && c->GetState() == STATE_ZOMBIE) return c->GetPid();
    }
    return -1;
}

bool ProcessManager::WaitCurrent() {
    // [TODO - 成员B] 实现 WAIT 系统调用：
    // 1. 检查当前进程是否有 STATE_ZOMBIE 状态的子进程；若有则立即回收（置为 STATE_TERMINATED，
    //    调用 parent->RemoveChild(zpid)）并返回 true（不阻塞）。
    // 2. 若仍有活跃子进程，则调用 BlockCurrentProcess(STATE_WAITING) 挂起父进程并返回 false。
    // 3. 若无任何子进程，直接返回 true。
    return true;
}

void ProcessManager::RecordProcessCompletion(const PCB* pcb, int current_tick) {
    if (!pcb || pcb->GetPid() <= 1) return;
    int pid = pcb->GetPid();
    if (accounted_pids_.count(pid) > 0) return;
    accounted_pids_.insert(pid);
    completed_count_++;
    int tat = current_tick - pcb->GetCreateTick();
    if (tat < 0) tat = 0;
    total_turnaround_ += tat;
    int svc = pcb->GetServiceTicks() > 0 ? pcb->GetServiceTicks() : 1;
    double wt = static_cast<double>(tat) / static_cast<double>(svc);
    if (wt > max_weighted_turnaround_) max_weighted_turnaround_ = wt;
}

void ProcessManager::CascadeTerminate(int pid, int current_tick) {
    PCB* pcb = GetPCB(pid);
    if (!pcb || pcb->GetState() == STATE_TERMINATED) return;
    RecordProcessCompletion(pcb, current_tick);
    pcb->SetState(STATE_TERMINATED);
    if (callbacks_) {
        callbacks_->OnProcessTerminated(pid);
    }
}

bool ProcessManager::ExitCurrent(int current_tick) {
    if (running_pid_ <= 1) return false;
    PCB* pcb = GetPCB(running_pid_);
    if (!pcb) return false;
    int pid = pcb->GetPid();
    RecordProcessCompletion(pcb, current_tick);

    // [TODO - 成员B] 完善退出与僵尸回收逻辑：
    // 1. 触发 callbacks_->OnProcessTerminated(pid) 释放内存、锁与磁盘块。
    // 2. 若父进程正在 STATE_WAITING 等待，则唤醒父进程并回收自身；
    //    否则（若父进程非 init 且仍存活）先置为 STATE_ZOMBIE 等待父进程 WAIT。
    // 3. 重新调度下一个就绪进程。
    pcb->SetState(STATE_TERMINATED);
    if (callbacks_) callbacks_->OnProcessTerminated(pid);
    DispatchNext();
    return true;
}

bool ProcessManager::ForceAbortProcess(int pid, int current_tick) {
    // [TODO - 成员B] 实现死锁恢复时的强制终止（供 Kernel 死锁检测回调）：
    // 1. 禁止终止 init (PID<=1)。
    // 2. 调用 CascadeTerminate(pid, current_tick) 清理进程及其资源（完成计数与周转统计由该函数自动记录）。
    // 3. 若当前正在运行的正是该进程，调用 DispatchNext()。
    (void)pid;
    (void)current_tick;
    return false;
}

void ProcessManager::ApplyAging(int current_tick) {
    // [TODO - 成员B] 实现 MLFQ 老化（Aging）防饥饿机制：
    // 遍历 level 1..NUM_MLFQ_LEVELS-1 的就绪队列，若某进程等待时长 (current_tick - GetLastReadyTick()) >= AGE_THRESHOLD，
    // 将其提升至更高优先级队列（level - 1）并刷新 last_ready_tick，以优化 W4 平均周转时间 SLA。
    (void)current_tick;
}

void ProcessManager::OnClockTick(int current_tick) {
    ApplyAging(current_tick);
    if (running_pid_ <= 1) {
        DispatchNext();
        return;
    }
    PCB* cur = GetPCB(running_pid_);
    if (!cur || cur->GetState() != STATE_RUNNING) {
        DispatchNext();
        return;
    }
    cur->ConsumeCpuTick();
    if (cur->GetQuantumRemaining() <= 0) {
        // [TODO - 成员B] 在 MLFQ 模式下，时间片用完应执行降级（priority_level + 1，上限 NUM_MLFQ_LEVELS - 1），
        // 记录 last_ready_tick = current_tick，重新入队并 DispatchNext()。
        int next_lvl = cur->GetPriorityLevel();
        cur->SetLastReadyTick(current_tick);
        EnqueueReady(cur->GetPid(), next_lvl);
        DispatchNext();
    }
}

void ProcessManager::BlockCurrentProcess(ProcessState reason) {
    if (running_pid_ <= 1) return;
    PCB* cur = GetPCB(running_pid_);
    if (!cur) return;
    cur->SetState(reason);
    DispatchNext();
}

void ProcessManager::WakeupProcess(int pid, bool io_boost) {
    PCB* pcb = GetPCB(pid);
    if (!pcb || pcb->GetState() == STATE_TERMINATED || pcb->GetState() == STATE_ZOMBIE) return;
    int target_lvl = pcb->GetPriorityLevel();
    // [TODO - 成员B] 当 policy_ == POLICY_MLFQ 且 io_boost == true 时，
    // 对 I/O 唤醒进程给予优先级提升（如提升至 level 0），减少交互与 I/O 密集型任务等待。
    (void)io_boost;
    if (callbacks_) pcb->SetLastReadyTick(callbacks_->GetCurrentTick());
    EnqueueReady(pid, target_lvl);
    if (running_pid_ == 1) {
        DispatchNext();
    }
}

PCB* ProcessManager::GetPCB(int pid) const {
    std::map<int, PCB*>::const_iterator it = pcb_table_.find(pid);
    return (it == pcb_table_.end()) ? NULL : it->second;
}

int ProcessManager::GetUserProcessCount() const {
    int cnt = 0;
    for (std::map<int, PCB*>::const_iterator it = pcb_table_.begin(); it != pcb_table_.end(); ++it) {
        if (it->first > 1 &&
            it->second->GetState() != STATE_TERMINATED &&
            it->second->GetState() != STATE_ZOMBIE) {
            cnt++;
        }
    }
    return cnt;
}

double ProcessManager::GetAverageTurnaround() const {
    if (completed_count_ == 0) return 0.0;
    return static_cast<double>(total_turnaround_) / static_cast<double>(completed_count_);
}

void ProcessManager::PrintProcessSnapshot(int current_tick) const {
    std::cout << "=== Process Table (Tick=" << current_tick << ") ===\n";
    for (std::map<int, PCB*>::const_iterator it = pcb_table_.begin(); it != pcb_table_.end(); ++it) {
        const PCB* p = it->second;
        std::cout << "  PID=" << p->GetPid() << " PPID=" << p->GetParentPid()
                  << " Name=" << p->GetName() << " State=" << StateToString(p->GetState())
                  << " Lvl=" << p->GetPriorityLevel()
                  << " PC=" << p->GetPC() << "/" << p->GetCode().size() << "\n";
    }
}

} // namespace minios

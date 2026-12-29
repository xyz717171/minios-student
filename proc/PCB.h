#ifndef MINIOS_PCB_H
#define MINIOS_PCB_H

#include "../common/Types.h"
#include <string>
#include <vector>

namespace minios {

class PCB {
public:
    PCB(int pid, int parent_pid, const std::string& name, int create_tick,
        const std::vector<Instruction>& code, int start_pc = 0);
    ~PCB();

    int GetPid() const { return pid_; }
    int GetParentPid() const { return parent_pid_; }
    const std::string& GetName() const { return name_; }
    ProcessState GetState() const { return state_; }
    int GetPriorityLevel() const { return priority_level_; }
    int GetQuantumRemaining() const { return quantum_remaining_; }
    int GetCpuTicksUsed() const { return cpu_ticks_used_; }
    int GetServiceTicks() const { return service_ticks_; }
    int GetPriorityHint() const { return priority_hint_; }
    int GetCreateTick() const { return create_tick_; }
    int GetLastReadyTick() const { return last_ready_tick_; }

    // Virtual CPU instruction state
    size_t GetPC() const { return pc_; }
    bool HasMoreInstructions() const { return pc_ < code_.size(); }
    const Instruction& CurrentInstruction() const { return code_[pc_]; }
    const std::vector<Instruction>& GetCode() const { return code_; }
    void AdvancePC() { pc_++; compute_left_ = -1; }

    int GetComputeLeft() const { return compute_left_; }
    void SetComputeLeft(int c) { compute_left_ = c; }

    void SetState(ProcessState st) { state_ = st; }
    void SetPriorityLevel(int lvl) { priority_level_ = lvl; }
    void SetQuantumRemaining(int q) { quantum_remaining_ = q; }
    void ConsumeCpuTick() { cpu_ticks_used_++; if (quantum_remaining_ > 0) quantum_remaining_--; }
    void SetLastReadyTick(int t) { last_ready_tick_ = t; }
    void AddServiceTick() { service_ticks_++; }
    void SetPriorityHint(int h) { priority_hint_ = h; }

    void AddChild(int child_pid);
    void RemoveChild(int child_pid);
    bool HasChildren() const { return !children_.empty(); }
    const std::vector<int>& GetChildren() const { return children_; }
    void ClearChildren() { children_.clear(); }

private:
    int pid_;
    int parent_pid_;
    std::string name_;
    ProcessState state_;
    int priority_level_;
    int quantum_remaining_;
    int cpu_ticks_used_;
    int service_ticks_;
    int priority_hint_;
    int create_tick_;
    int last_ready_tick_;

    std::vector<Instruction> code_;
    size_t pc_;
    int compute_left_; // Remaining ticks for current OP_COMPUTE instruction

    std::vector<int> children_;
};

} // namespace minios

#endif // MINIOS_PCB_H

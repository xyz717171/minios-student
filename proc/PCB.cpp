#include "PCB.h"
#include "../hw_hal/hw_hal_loader.h"
#include <algorithm>

namespace minios {

PCB::PCB(int pid, int parent_pid, const std::string& name, int create_tick,
         const std::vector<Instruction>& code, int start_pc)
    : pid_(pid),
      parent_pid_(parent_pid),
      name_(name),
      state_(STATE_NEW),
      priority_level_(0),
      quantum_remaining_(1),
      cpu_ticks_used_(0),
      service_ticks_(0),
      priority_hint_(1),
      create_tick_(create_tick),
      last_ready_tick_(create_tick),
      code_(code),
      pc_(start_pc >= 0 ? static_cast<size_t>(start_pc) : 0),
      compute_left_(-1) {
    if (pid_ > 1 && HwHal::IsReady() && HwHal::Get().acct_proc_spawn) {
        // 系统进程记账：记录进程创建时刻（用于统一性能统计）
        HwHal::Get().acct_proc_spawn(pid_, priority_hint_);
    }
}

PCB::~PCB() {
    if (pid_ > 1 && HwHal::IsReady() && HwHal::Get().acct_proc_exit) {
        // 系统进程记账兜底（按 PID 幂等，仅在尚未完成退出记账时生效）
        HwHal::Get().acct_proc_exit(pid_, service_ticks_);
    }
    children_.clear();
}

void PCB::AddChild(int child_pid) {
    children_.push_back(child_pid);
}

void PCB::RemoveChild(int child_pid) {
    std::vector<int>::iterator it = std::find(children_.begin(), children_.end(), child_pid);
    if (it != children_.end()) {
        children_.erase(it);
    }
}

} // namespace minios

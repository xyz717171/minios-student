#include "DeviceManager.h"
#include <iostream>
#include <algorithm>

namespace minios {

DeviceManager::DeviceManager(IKernelCallbacks* callbacks) : callbacks_(callbacks) {
    DeviceControlBlock printer;
    printer.dev_id = 0;
    printer.name = "Printer-SPOOL";
    printer.type = DEV_SPOOLING;
    printer.spool_capacity = 3;
    devices_.push_back(printer);

    DeviceControlBlock scanner;
    scanner.dev_id = 1;
    scanner.name = "Scanner-EXCL";
    scanner.type = DEV_EXCLUSIVE;
    scanner.spool_capacity = 0;
    devices_.push_back(scanner);

    resources_.resize(MAX_RESOURCES);
    for (int i = 0; i < MAX_RESOURCES; ++i) {
        resources_[i].res_id = i;
        resources_[i].holder_pid = -1;
    }
}

DeviceManager::~DeviceManager() {}

void DeviceManager::StepDevices() {
    // [TODO - 成员D] 推进所有忙碌设备的硬件计时器（每 Tick 减 1）：
    // 当 remaining_ticks <= 0 时：
    // - 若为独占设备，唤醒刚完成任务的进程 callbacks_->OnProcessWakeup(done_pid, true)；
    // - 依次从 spool_buffer 或 wait_queue 取出下一个作业继续执行（SPOOLing 作业提交时已异步返回，
    //   若 wait_queue 中有因假脱机井满而阻塞的进程，空出槽位后将其移入 spool_buffer 并唤醒）。
}

bool DeviceManager::RequestDevice(int pid, int dev_id, int duration) {
    // [TODO - 成员D] 实现 DEV_REQ 指令对应的设备申请：
    // - 独占设备（DEV_EXCLUSIVE）：空闲则占用并阻塞进程等待完成；忙碌则加入 wait_queue 并阻塞。
    // - 假脱机设备（DEV_SPOOLING）：若设备空闲直接启动并立即返回 true（不阻塞）；
    //   若忙碌且 spool_buffer 未满则加入假脱机缓冲区并立即返回 true；若井满则入 wait_queue 并阻塞返回 false。
    (void)pid;
    (void)dev_id;
    (void)duration;
    return true;
}

bool DeviceManager::AcquireResource(int pid, int res_id) {
    // [TODO - 成员D] 实现互斥锁申请（LOCK）：
    // 若锁空闲或已由本进程持有，则占有并返回 true；否则加入 wait_queue、通知阻塞并返回 false。
    (void)pid;
    (void)res_id;
    return true;
}

bool DeviceManager::ReleaseResource(int pid, int res_id) {
    // [TODO - 成员D] 实现互斥锁释放（UNLOCK）：
    // 校验持有者，若 wait_queue 非空则将锁移交队首进程并调用 callbacks_->OnProcessWakeup(next_pid, true)。
    (void)pid;
    (void)res_id;
    return true;
}

bool DeviceManager::DfsDetectCycle(int node,
                                   const std::map<int, std::vector<int> >& adj,
                                   std::map<int, int>& color,
                                   std::vector<int>& path,
                                   std::vector<int>& cycle_out) const {
    (void)node; (void)adj; (void)color; (void)path; (void)cycle_out;
    return false;
}

bool DeviceManager::DetectDeadlock(std::vector<int>& cycle_out) const {
    // [TODO - 成员D] 基于资源等待图（Wait-For Graph, WFG）实现三色 DFS 死锁环路检测：
    // 若进程 A 在某资源锁的 wait_queue 中，且该锁当前持有者为进程 B，则构建有向边 A -> B；
    // 检测到环路时将环上 PID 序列写入 cycle_out 并返回 true。
    cycle_out.clear();
    return false;
}

void DeviceManager::ReleaseAllForProcess(int pid) {
    // [TODO - 成员D] 进程终止/强杀时回收其占用的全部互斥锁与设备等待队列项，
    // 并将释放出的锁唤醒并移交给下一个等待进程。
    (void)pid;
}


int DeviceManager::CountHeldLocks() const {
    int cnt = 0;
    for (size_t i = 0; i < resources_.size(); ++i) {
        if (resources_[i].holder_pid != -1) cnt++;
    }
    return cnt;
}

bool DeviceManager::HasActiveDevices() const {
    for (size_t i = 0; i < devices_.size(); ++i) {
        if (devices_[i].active_pid != -1 || !devices_[i].spool_buffer.empty() || !devices_[i].wait_queue.empty()) {
            return true;
        }
    }
    return false;
}

void DeviceManager::PrintDeviceSnapshot() const {
    std::cout << "=== Devices & Locks (HeldLocks=" << CountHeldLocks() << ") ===\n";
    for (size_t i = 0; i < devices_.size(); ++i) {
        const DeviceControlBlock& d = devices_[i];
        std::cout << "  Dev[" << d.dev_id << "] " << d.name << " ActivePID=" << d.active_pid
                  << " Rem=" << d.remaining_ticks << " Spool=" << d.spool_buffer.size()
                  << " Wait=" << d.wait_queue.size() << "\n";
    }
}

} // namespace minios

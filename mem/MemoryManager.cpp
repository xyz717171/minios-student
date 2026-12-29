#include "MemoryManager.h"
#include "../hw_hal/hw_hal_loader.h"
#include <iostream>
#include <iomanip>

namespace minios {

MemoryManager::MemoryManager(unsigned int ram_bytes, unsigned int page_size, PageReplPolicy policy)
    : ram_bytes_(ram_bytes),
      page_size_(page_size > 0 ? page_size : 4096),
      num_frames_(ram_bytes / (page_size > 0 ? page_size : 4096)),
      policy_(policy),
      access_seq_(0),
      clock_hand_(0),
      total_accesses_(0),
      page_faults_(0),
      swap_outs_(0),
      swap_ins_(0) {
    if (num_frames_ == 0) num_frames_ = 1;
    frames_.resize(num_frames_);
}

MemoryManager::~MemoryManager() {}

int MemoryManager::FindFreeFrame() const {
    for (unsigned int i = 0; i < num_frames_; ++i) {
        if (frames_[i].IsFree()) return static_cast<int>(i);
    }
    return -1;
}

int MemoryManager::SelectVictimLRU() const {
    // [TODO - 成员C] 实现 LRU 页面置换被淘汰页框选择：
    // 在所有未 pinned 的物理页框中，选择 last_access_seq 最小的页框号返回。
    return 0;
}

int MemoryManager::SelectVictimClock() {
    // [TODO - 成员C] 实现改进型 CLOCK（二次机会+脏页优先保留）页面置换算法：
    // 扫描优先级：(R=0, M=0) -> (R=0, M=1) 同时清除途经帧的 R 位，多轮循环确保必能选出被淘汰页框。
    // 提示：相比普通 FIFO/随机置换，改进型 CLOCK 或 LRU 可显著降低 W4 缺页率与脏页换出次数。
    int victim = static_cast<int>(clock_hand_);
    clock_hand_ = (clock_hand_ + 1) % num_frames_;
    return victim;
}

void MemoryManager::EvictFrame(int frame_id) {
    if (frame_id < 0 || static_cast<unsigned int>(frame_id) >= num_frames_) return;
    FrameEntry& f = frames_[frame_id];
    if (f.pid > 0) {
        PageTableEntry& pte = page_tables_[f.pid][f.page_no];
        if (f.dirty || pte.dirty) {
            swap_outs_++;
            pte.in_swap = true;
            pte.dirty = false;
        }
        pte.valid = false;
        pte.frame_id = -1;
    }
    f.Clear();
}

bool MemoryManager::TryAccess(int pid, unsigned int vaddr, bool is_write, int& out_page_no) {
    // [TODO - 成员C] 实现第一阶段 MMU 地址翻译（请求分页）：
    // 1. 计算页号 out_page_no = static_cast<int>(vaddr / page_size_)，递增 total_accesses_ 与 access_seq_。
    // 2. 查询 page_tables_[pid][out_page_no]：
    //    - 若 valid == true：命中！更新 pte 及对应物理页框的 referenced/dirty/last_access_seq，返回 true。
    //    - 若 valid == false：缺页！递增 page_faults_ 并返回 false（由 Kernel 发起磁盘异步换入）。
    (void)pid;
    (void)is_write;
    out_page_no = static_cast<int>(vaddr / page_size_);
    total_accesses_++;
    return true;
}

void MemoryManager::CompleteSwapIn(int pid, int page_no, bool is_write) {
    // [TODO - 成员C] 实现第二阶段缺页换入完成回调处理：
    // 1. 递增 swap_ins_（若该页此前已被换出至交换区，则递增换入计数）。
    // 2. 优先调用 FindFreeFrame()；若无空闲帧，依据 policy_ 调用 SelectVictimLRU() 或 SelectVictimClock()
    //    并执行 EvictFrame(victim)。
    // 3. 建立物理页框与页表项映射（valid=true, frame_id, referenced=true, dirty|=is_write, last_access_seq）。
    (void)pid;
    (void)page_no;
    (void)is_write;
}

void MemoryManager::FreeProcessMemory(int pid) {
    for (unsigned int i = 0; i < num_frames_; ++i) {
        if (frames_[i].pid == pid) {
            frames_[i].pid = 0;
        }
    }
}

double MemoryManager::GetFaultRate() const {
    if (total_accesses_ == 0) return 0.0;
    return (100.0 * static_cast<double>(page_faults_)) / static_cast<double>(total_accesses_);
}

int MemoryManager::CountUsedFrames() const {
    int cnt = 0;
    for (unsigned int i = 0; i < num_frames_; ++i) {
        if (!frames_[i].IsFree()) cnt++;
    }
    return cnt;
}

void MemoryManager::PrintMemorySnapshot() const {
    std::cout << "=== Memory Frames (" << CountUsedFrames() << "/" << num_frames_
              << " used, Faults=" << page_faults_ << "/" << total_accesses_ << ") ===\n";
    for (unsigned int i = 0; i < num_frames_; ++i) {
        const FrameEntry& f = frames_[i];
        std::cout << "  Frame[" << i << "] PID=" << f.pid << " Page=" << f.page_no
                  << " R=" << f.referenced << " D=" << f.dirty << "\n";
    }
}

} // namespace minios

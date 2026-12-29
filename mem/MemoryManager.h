#ifndef MINIOS_MEMORY_MANAGER_H
#define MINIOS_MEMORY_MANAGER_H

#include "../common/Types.h"
#include <map>
#include <vector>

namespace minios {

struct PageTableEntry {
    bool valid;
    int frame_id;
    bool dirty;
    bool referenced;
    bool in_swap;
    int last_access_seq;

    PageTableEntry()
        : valid(false), frame_id(-1), dirty(false),
          referenced(false), in_swap(false), last_access_seq(0) {}
};

struct FrameEntry {
    int pid;          // 0 = free
    int page_no;
    bool referenced;
    bool dirty;
    bool pinned;      // True while a Swap-In disk transfer is in-flight for this frame
    int last_access_seq;

    FrameEntry() : pid(0), page_no(-1), referenced(false), dirty(false), pinned(false), last_access_seq(0) {}
    bool IsFree() const { return pid == 0 && !pinned; }
    void Clear() {
        pid = 0; page_no = -1; referenced = false; dirty = false; pinned = false; last_access_seq = 0;
    }
};

class MemoryManager {
public:
    MemoryManager(unsigned int ram_bytes, unsigned int page_size, PageReplPolicy policy);
    ~MemoryManager();

    // Phase 1: MMU translation on LOAD/STORE.
    // Returns true on HIT; returns false on PAGE FAULT (caller must trap & start Swap-In I/O).
    bool TryAccess(int pid, unsigned int vaddr, bool is_write, int& out_page_no);

    // Phase 2: Called when Disk 0 completes Swap-In for (pid, page_no).
    // Selects free/victim frame (LRU or Enhanced CLOCK), evicts dirty victim if needed, maps page.
    void CompleteSwapIn(int pid, int page_no, bool is_write);

    void FreeProcessMemory(int pid);

    int GetAccessCount() const { return total_accesses_; }
    int GetLastAccessCycles() const { return last_access_cycles_; }
    int GetPageFaultCount() const { return page_faults_; }
    int GetSwapOutCount() const { return swap_outs_; }
    int GetSwapInCount() const { return swap_ins_; }
    double GetFaultRate() const;
    int CountUsedFrames() const;
    void PrintMemorySnapshot() const;

private:
    unsigned int ram_bytes_;
    unsigned int page_size_;
    unsigned int num_frames_;
    PageReplPolicy policy_;
    int access_seq_;
    unsigned int clock_hand_;

    int total_accesses_;
    int page_faults_;
    int swap_outs_;
    int swap_ins_;
    int last_access_cycles_;

    std::vector<FrameEntry> frames_;
    std::map<int, std::map<int, PageTableEntry> > page_tables_;

    int FindFreeFrame() const;
    int SelectVictimLRU() const;
    int SelectVictimClock();
    void EvictFrame(int frame_id);
};

} // namespace minios

#endif // MINIOS_MEMORY_MANAGER_H

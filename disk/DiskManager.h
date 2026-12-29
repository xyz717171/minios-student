#ifndef MINIOS_DISK_MANAGER_H
#define MINIOS_DISK_MANAGER_H

#include "../common/Types.h"
#include <list>
#include <vector>

namespace minios {

struct DiskRequest {
    int pid;
    int track;
    bool is_swap;
    int swap_page;
    bool is_write;

    DiskRequest(int p = -1, int t = 0, bool sw = false, int sp = -1, bool w = false)
        : pid(p), track(t), is_swap(sw), swap_page(sp), is_write(w) {}
};

class HardDisk {
public:
    static const int TOTAL_BLOCKS = 64;

    HardDisk(int disk_id, DiskSchedPolicy policy);
    ~HardDisk();

    void SubmitRequest(const DiskRequest& req);
    bool StepTick(DiskRequest& out_done);
    void RemoveProcess(int pid);

    std::vector<int> AllocateBlocks(int pid, int count);
    bool FreeBlock(int blk_id);
    void FreeAllBlocksOfProcess(int pid);

    int GetDiskId() const { return disk_id_; }
    int GetCurrentTrack() const { return current_track_; }
    long long GetTotalSeek() const { return total_seek_; }
    int GetCompletedCount() const { return completed_count_; }
    int GetQueueLength() const { return static_cast<int>(io_queue_.size()) + (IsIdle() ? 0 : 1); }
    int GetFreeBlockCount() const;
    int GetUsedBlockCount() const { return TOTAL_BLOCKS - GetFreeBlockCount(); }
    bool IsIdle() const { return active_req_.pid == -1; }

    void PrintStatus() const;

private:
    int disk_id_;
    DiskSchedPolicy policy_;
    DiskDirection direction_;
    std::list<DiskRequest> io_queue_;
    DiskRequest active_req_;
    int current_track_;
    int remaining_ticks_;
    long long total_seek_;
    int completed_count_;
    std::vector<int> block_owner_;

    int ComputeServiceTicks(int from_track, const DiskRequest& req) const;
    void StartRequest(const DiskRequest& req);
    void InsertSCAN(const DiskRequest& req);
    std::list<DiskRequest>::iterator PickNextSSTF();
};

class DiskManager {
public:
    DiskManager(int num_disks, DiskSchedPolicy policy, IKernelCallbacks* callbacks);
    ~DiskManager();

    void StepDisks();

    bool RequestDiskIO(int pid, int disk_id, int track, bool is_write = false);
    bool RequestSwapIn(int pid, int page_no, bool is_write);

    bool AllocateBlocks(int pid, int disk_id, int count);
    bool FreeBlock(int disk_id, int blk_id);
    void RemoveProcessFromAllDisks(int pid);

    long long GetTotalSeekAllDisks() const;
    int CountUsedBlocksAllDisks() const;
    bool HasActiveDiskIO() const;
    bool IsDiskBusy(int disk_id) const;
    void PrintDiskSnapshot() const;

private:
    struct DiskPressure {
        long long last_ops;
        long long last_io_cycles;
        long long last_throttles;
        long long last_gc_stalls;
        int cost_ewma_x16;   /* 近阶段单请求平均服务周期（放大16倍） */
        int cold_cost_x16;   /* 观测到的最低（冷态）服务周期（放大16倍） */
        int cooldown_until_; /* 该盘热节流/GC 后的保持窗口（迟滞） */
        bool sampled;
        DiskPressure()
            : last_ops(0), last_io_cycles(0), last_throttles(0),
              last_gc_stalls(0), cost_ewma_x16(0), cold_cost_x16(0),
              cooldown_until_(0), sampled(false) {}
    };

    void RefreshHardwarePressure(int now_tick);
    int SelectSwapDisk(int swap_track, int now_tick) const;
    void AdaptIrqCoalescing(int now_tick, int gap, int done_disk, bool cross_disk);

    std::vector<HardDisk*> disks_;
    IKernelCallbacks* callbacks_;
    int ssd_swap_counter_;
    std::vector<DiskPressure> pressure_;
    int irq_window_;
    int irq_last_change_tick_;
    int irq_last_completion_tick_;
    int irq_gap_ewma_;
    int irq_burst_score_;
    int irq_last_burst_tick_;
    int EstimateSwapCostX16(int disk_id, int now_tick) const;
    int last_pressure_tick_;
    int last_done_tick_[2];  /* 各盘最近一次完成时刻，用于识别异构双盘并发中断流 */
};

} // namespace minios

#endif // MINIOS_DISK_MANAGER_H

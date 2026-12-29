#include "DiskManager.h"
#include "../hw_hal/hw_hal_loader.h"
#include <iostream>
#include <cstdlib>
#include <climits>

namespace minios {

HardDisk::HardDisk(int disk_id, DiskSchedPolicy policy)
    : disk_id_(disk_id),
      policy_(policy),
      direction_(DIR_INC),
      active_req_(-1, 0, false, -1, false),
      current_track_(0),
      remaining_ticks_(0),
      total_seek_(0),
      completed_count_(0),
      block_owner_(TOTAL_BLOCKS, 0) {}

HardDisk::~HardDisk() {}

int HardDisk::ComputeServiceTicks(int from_track, const DiskRequest& req) const {
    if (HwHal::IsReady()) {
        int is_write = req.is_write ? 1 : 0;
        int qd = static_cast<int>(io_queue_.size()) + 1;
        return HwHal::Get().disk_calc_service_cycles(disk_id_, from_track, req.track, is_write, qd);
    }
    int dist = std::abs(req.track - from_track);
    int t = 1 + (dist / 25);
    return (t < 1) ? 1 : t;
}

void HardDisk::StartRequest(const DiskRequest& req) {
    int old_track = current_track_;
    int dist = std::abs(req.track - old_track);
    total_seek_ += dist;
    // [成员E] 缺陷排查：电梯扫描期间队列已按 direction_ 排好序，
    // 若每步都按单次磁道位移改写方向，会造成提前反向并打乱扫描顺序。
    // 仅当原行进方向上已无待服务请求时才掉头；队列为空时按磁头位移确定新方向。
    const bool elevator = (policy_ == DISK_SCAN || policy_ == DISK_LOOK);
    if (!elevator || io_queue_.empty()) {
        if (req.track > old_track) direction_ = DIR_INC;
        else if (req.track < old_track) direction_ = DIR_DEC;
    } else {
        bool has_further = false;
        for (std::list<DiskRequest>::const_iterator it = io_queue_.begin(); it != io_queue_.end(); ++it) {
            if (direction_ == DIR_INC ? (it->track >= old_track) : (it->track <= old_track)) {
                has_further = true;
                break;
            }
        }
        if (!has_further) direction_ = (direction_ == DIR_INC) ? DIR_DEC : DIR_INC;
    }
    current_track_ = req.track;
    active_req_ = req;
    remaining_ticks_ = ComputeServiceTicks(old_track, req);
}

void HardDisk::InsertSCAN(const DiskRequest& req) {
    // [成员E] SCAN/LOOK 电梯调度的有序插入：
    // 按当前磁头行进方向将请求分为“前方”（同向待扫）与“后方”（掉头后待扫）两段；
    // 前方段沿行进方向升序/降序排列，后方段按掉头后的方向排序（后方段整体排在前方段之后）；
    // 同磁道请求保持先来先服务，避免饥饿并保证每次扫描覆盖全部待服务磁道。
    const int head = current_track_;
    const bool inc = (direction_ == DIR_INC);
    for (std::list<DiskRequest>::iterator it = io_queue_.begin(); it != io_queue_.end(); ++it) {
        const bool cur_ahead = inc ? ((*it).track >= head) : ((*it).track <= head);
        const bool req_ahead = inc ? (req.track >= head) : (req.track <= head);
        if (cur_ahead != req_ahead) {
            if (req_ahead) {
                io_queue_.insert(it, req);
                return;
            }
            continue;
        }
        if (inc) {
            if (cur_ahead && req.track < (*it).track) { io_queue_.insert(it, req); return; }
            if (!cur_ahead && req.track > (*it).track) { io_queue_.insert(it, req); return; }
        } else {
            if (cur_ahead && req.track > (*it).track) { io_queue_.insert(it, req); return; }
            if (!cur_ahead && req.track < (*it).track) { io_queue_.insert(it, req); return; }
        }
    }
    io_queue_.push_back(req);
}

std::list<DiskRequest>::iterator HardDisk::PickNextSSTF() {
    // [成员E] SSTF：遍历等待队列，选取距当前磁头 current_track_ 寻道距离最近的请求；
    // 距离相等时保留队列中先到达的请求，保证公平性与结果确定性。
    std::list<DiskRequest>::iterator best = io_queue_.begin();
    int best_dist = std::abs(best->track - current_track_);
    for (std::list<DiskRequest>::iterator it = io_queue_.begin(); it != io_queue_.end(); ++it) {
        int dist = std::abs(it->track - current_track_);
        if (dist < best_dist) {
            best = it;
            best_dist = dist;
        }
    }
    return best;
}

void HardDisk::SubmitRequest(const DiskRequest& req) {
    if (IsIdle()) {
        StartRequest(req);
    } else {
        if (policy_ == DISK_SCAN || policy_ == DISK_LOOK) {
            InsertSCAN(req);
        } else {
            io_queue_.push_back(req);
        }
    }
}

bool HardDisk::StepTick(DiskRequest& out_done) {
    if (IsIdle()) return false;
    remaining_ticks_--;
    if (remaining_ticks_ > 0) return false;

    out_done = active_req_;
    completed_count_++;
    active_req_ = DiskRequest(-1, 0, false, -1, false);

    if (!io_queue_.empty()) {
        std::list<DiskRequest>::iterator next_it = io_queue_.begin();
        if (policy_ == DISK_SSTF) {
            next_it = PickNextSSTF();
        }
        DiskRequest next_req = *next_it;
        io_queue_.erase(next_it);
        StartRequest(next_req);
    }
    return true;
}

void HardDisk::RemoveProcess(int pid) {
    for (std::list<DiskRequest>::iterator it = io_queue_.begin(); it != io_queue_.end(); ) {
        if (it->pid == pid) it = io_queue_.erase(it);
        else ++it;
    }
    // [成员E] 缺陷排查：强杀进程若恰好占用磁盘活动请求，直接清空 active_req_
    // 会使磁盘进入“队列非空却 IsIdle() 为真”的停顿状态；此处立即调度下一个待服务请求。
    const bool cancel_active = (active_req_.pid == pid);
    if (cancel_active) {
        active_req_ = DiskRequest(-1, 0, false, -1, false);
        remaining_ticks_ = 0;
    }
    FreeAllBlocksOfProcess(pid);
    if (cancel_active && !io_queue_.empty()) {
        std::list<DiskRequest>::iterator next_it = io_queue_.begin();
        if (policy_ == DISK_SSTF) next_it = PickNextSSTF();
        DiskRequest next_req = *next_it;
        io_queue_.erase(next_it);
        StartRequest(next_req);
    }
}

std::vector<int> HardDisk::AllocateBlocks(int pid, int count) {
    std::vector<int> allocated;
    // [成员E] 位示图首次适应分配：
    // 先统计空闲块总量，不足 count 时整体失败（原子分配，不产生部分占用与泄漏）；
    // 随后按块号从小到大分配 count 个空闲块并将归属标记为 pid。
    if (pid <= 0 || count <= 0) return allocated;
    if (GetFreeBlockCount() < count) return allocated;
    allocated.reserve(static_cast<size_t>(count));
    for (int i = 0; i < TOTAL_BLOCKS && static_cast<int>(allocated.size()) < count; ++i) {
        if (block_owner_[i] == 0) {
            block_owner_[i] = pid;
            allocated.push_back(i);
        }
    }
    return allocated;
}

bool HardDisk::FreeBlock(int blk_id) {
    // [成员E] 位示图块回收：校验块号越界与重复释放，归还至空闲池。
    if (blk_id < 0 || blk_id >= TOTAL_BLOCKS) return false;
    if (block_owner_[blk_id] == 0) return false;
    block_owner_[blk_id] = 0;
    return true;
}

void HardDisk::FreeAllBlocksOfProcess(int pid) {
    for (int i = 0; i < TOTAL_BLOCKS; ++i) {
        if (block_owner_[i] == pid) block_owner_[i] = 0;
    }
}

int HardDisk::GetFreeBlockCount() const {
    int cnt = 0;
    for (int i = 0; i < TOTAL_BLOCKS; ++i) {
        if (block_owner_[i] == 0) cnt++;
    }
    return cnt;
}

void HardDisk::PrintStatus() const {
    std::cout << "[DISK#" << disk_id_ << "] Head=" << current_track_
              << " TotalSeek=" << total_seek_
              << " Done=" << completed_count_
              << " Queue=" << io_queue_.size()
              << " FreeBlks=" << GetFreeBlockCount() << "/" << TOTAL_BLOCKS << std::endl;
}

// ==================== DiskManager ====================

/* 成员E第3~4天实测标定常量（来源：probe/E_day3_probe_analysis.md、E_day4_*.md）
 * E3: SSD 队列深度 qd<=2 无拥塞、qd>=4 起明显排队；
 * E4: 热态读延迟约为冷态 5.1 倍，约 50 个空闲 tick 冷却恢复；
 * E5/E6: APIC 合并最优窗口 win=4（节省约65%），win>=6 劣化，切换重配需 4~8 周期。 */
static const int E_SSD_QUEUE_KNEE    = 4;
static const int E_COOLDOWN_TICKS    = 45;
static const int E_HOT_RATIO_NUM     = 5;   /* 热态判定：单请求均耗 >= 冷态的 2.5 倍 */
static const int E_HOT_RATIO_DEN     = 2;
static const int E_SSD_SWAP_BASE_X16 = 2 * 16;   /* E2 冷态 SSD 服务 2 周期 */
static const int E_HDD_SWAP_BASE_X16 = 12 * 16;  /* E2 冷态 HDD 对换区(150~197磁道)约 12 周期 */
static const int E_COOL_FLOOR_NUM    = 4;        /* 保持窗口内按冷态 4 倍估计热成本（E4 热态 5.1 倍） */
static const int E_QUEUE_COST_DEN    = 2;        /* 每个在途请求按冷态单请求成本 1/2 计排队增量 */
static const int E_DIVERT_MARGIN_X16 = 16;       /* 1 周期迟滞裕度，避免频繁换道 */
static const int E_IRQ_MAX_WINDOW    = 4;
static const int E_IRQ_DWELL_TICKS   = 20;  /* 最小驻留20 tick，抑制4~8周期重配抖动 */
static const int E_IRQ_IDLE_TICKS    = 12;

DiskManager::DiskManager(int num_disks, DiskSchedPolicy policy, IKernelCallbacks* callbacks)
    : callbacks_(callbacks), ssd_swap_counter_(0),
      irq_window_(0), irq_last_change_tick_(-1), irq_last_completion_tick_(-1),
      irq_gap_ewma_(0), irq_burst_score_(0), irq_last_burst_tick_(-1000),
      last_pressure_tick_(0) {
    last_done_tick_[0] = -1;
    last_done_tick_[1] = -1;
    if (num_disks < 1) num_disks = 1;
    for (int i = 0; i < num_disks; ++i) {
        disks_.push_back(new HardDisk(i, policy));
        pressure_.push_back(DiskPressure());
    }
}

DiskManager::~DiskManager() {
    for (size_t i = 0; i < disks_.size(); ++i) delete disks_[i];
    disks_.clear();
}

/* [成员E] 只读采样硬件统计，增量估计各盘单请求服务成本与热/GC 压力。
 * 不调用 probe/disk_calc_service_cycles，避免探测式调用污染硬件计费与热状态。 */
void DiskManager::RefreshHardwarePressure(int now_tick) {
    last_pressure_tick_ = now_tick;
    if (!HwHal::IsReady() || !HwHal::Get().disk_get_stats) return;
    for (size_t i = 0; i < disks_.size() && i < pressure_.size(); ++i) {
        HwDiskStats st;
        HwHal::Get().disk_get_stats(static_cast<int>(i), &st);
        DiskPressure& p = pressure_[i];
        if (!p.sampled) {
            p.last_ops = st.total_ops;
            p.last_io_cycles = st.total_io_cycles;
            p.last_throttles = st.total_thermal_throttles;
            p.last_gc_stalls = st.total_gc_stalls;
            p.sampled = true;
            continue;
        }
        long long d_ops = st.total_ops - p.last_ops;
        long long d_io  = st.total_io_cycles - p.last_io_cycles;
        long long d_th  = st.total_thermal_throttles - p.last_throttles;
        long long d_gc  = st.total_gc_stalls - p.last_gc_stalls;
        p.last_ops = st.total_ops;
        p.last_io_cycles = st.total_io_cycles;
        p.last_throttles = st.total_thermal_throttles;
        p.last_gc_stalls = st.total_gc_stalls;
        if (d_ops > 0) {
            long long inst_x16 = (d_io * 16) / d_ops;
            if (inst_x16 >= 16 && inst_x16 < 4096) {
                p.cost_ewma_x16 = (p.cost_ewma_x16 > 0)
                    ? (p.cost_ewma_x16 * 3 + static_cast<int>(inst_x16)) / 4
                    : static_cast<int>(inst_x16);
                if (p.cold_cost_x16 == 0 || inst_x16 < p.cold_cost_x16) {
                    p.cold_cost_x16 = static_cast<int>(inst_x16);
                }
            }
        } else if (disks_[i]->IsIdle() && p.cost_ewma_x16 > p.cold_cost_x16 && p.cold_cost_x16 > 0) {
            /* 盘空闲时按硬件冷却规律使成本估计回落至冷态基线 */
            int diff = p.cost_ewma_x16 - p.cold_cost_x16;
            p.cost_ewma_x16 -= (diff + 7) / 8;
        }
        /* 一旦观测到真实热节流，进入分流保持窗口（迟滞，避免冷热抖动） */
        if (d_th > 0 || d_gc >= 2) {
            int hold = (d_th > 0) ? E_COOLDOWN_TICKS : (E_COOLDOWN_TICKS / 2);
            if (now_tick + hold > p.cooldown_until_) p.cooldown_until_ = now_tick + hold;
        }
    }
}

/* [成员E第4天] 成本感知对称双盘分流：
 * 不再仅凭“出现热节流”就盲目把对换请求从 SSD 迁移至 HDD。依据 E1/E2/E4 实测：
 * HDD 对换区(150~197 磁道)冷态约 12 周期，而热态 SSD 约 10.2 周期，
 * 单纯热节流时迁移反而更慢；只有当另一块盘“实测/冷却估计成本 + 排队代价”
 * 明显低于当前盘（留出 1 周期迟滞裕度）时才分流，兼顾拥塞与热节流两类工况。 */
int DiskManager::EstimateSwapCostX16(int disk_id, int now_tick) const {
    const DiskPressure& p = pressure_[disk_id];
    int fallback = (disk_id == 1) ? E_SSD_SWAP_BASE_X16 : E_HDD_SWAP_BASE_X16;
    int base = (p.cold_cost_x16 > 0) ? p.cold_cost_x16 : fallback;
    int cost = (p.cost_ewma_x16 > 0) ? p.cost_ewma_x16 : base;
    /* 冷却保持窗口内按热态下界估计，避免节流刚结束就误判恢复 */
    if (now_tick < p.cooldown_until_ && cost < base * E_COOL_FLOOR_NUM) {
        cost = base * E_COOL_FLOOR_NUM;
    }
    /* 队列拥塞代价：在途请求越多，排队增量越大（E3 qd>=4 拐点） */
    cost += disks_[disk_id]->GetQueueLength() * (base / E_QUEUE_COST_DEN);
    /* 成本比显著升高同样视作热/拥塞状态 */
    if (p.cold_cost_x16 > 0 && p.cost_ewma_x16 * E_HOT_RATIO_DEN >= p.cold_cost_x16 * E_HOT_RATIO_NUM) {
        if (cost < p.cost_ewma_x16) cost = p.cost_ewma_x16;
    }
    return cost;
}

int DiskManager::SelectSwapDisk(int swap_track, int now_tick) const {
    if (disks_.size() < 2) return 0;
    (void)swap_track;
    const int fast = 1;   /* 框架双盘契约：Disk0 HDD，Disk1 SSD */
    const int slow = 0;
    int fast_cost = EstimateSwapCostX16(fast, now_tick);
    int slow_cost = EstimateSwapCostX16(slow, now_tick);
    if (slow_cost + E_DIVERT_MARGIN_X16 < fast_cost) return slow;
    return fast;
}

/* [成员E第4天] 异构双盘并发感知的 APIC 自适应中断合并（突发触发 + 长迟滞）：
 * E5/E6 实测：win=4 时突发中断约省 65%，win>=6 劣化，窗口重配每次 4~8 周期；
 * E2 实测：SSD 单次完成 2 周期、HDD 长寻道 12 周期，纯 HDD 顺序扫描无需合并，
 * 过早合并只会增加唤醒等待。因此仅当密集完成来自 SSD，或 16 tick 内双盘均有完成
 * （异构并发中断流）时才累计突发分；一次密集对（+2）即达阈值，但需驻留 20 tick，
 * 空闲 90 tick（约 2 倍 E4 散热窗口）后才回落至 0，兼顾突发吞吐与稀疏唤醒延迟。 */
void DiskManager::AdaptIrqCoalescing(int now_tick, int gap, int done_disk, bool cross_disk) {
    const int burst_threshold = 2;   /* 一次密集完成对即认定进入突发阶段 */
    const int idle_release = 90;     /* 空闲 90 tick 后退出合并，抑制频繁重配 */
    if (gap > 0) {
        irq_gap_ewma_ = (irq_gap_ewma_ > 0) ? (irq_gap_ewma_ * 3 + gap) / 4 : gap;
        if (gap <= E_IRQ_MAX_WINDOW && (done_disk == 1 || cross_disk)) {
            irq_burst_score_ += 2;
            irq_last_burst_tick_ = now_tick;
        }
    }
    if (now_tick - irq_last_burst_tick_ > E_IRQ_IDLE_TICKS && irq_burst_score_ > 0) {
        irq_burst_score_--;
    }
    if (!HwHal::IsReady() || !HwHal::Get().irq_set_coalesce_ex) return;
    int target = irq_window_;
    if (target == 0) {
        if (irq_burst_score_ >= burst_threshold && now_tick - irq_last_change_tick_ >= E_IRQ_DWELL_TICKS) {
            target = E_IRQ_MAX_WINDOW;
        }
    } else if (irq_burst_score_ == 0 && now_tick - irq_last_burst_tick_ >= idle_release
               && now_tick - irq_last_change_tick_ >= E_IRQ_DWELL_TICKS) {
        target = 0;
    }
    if (target != irq_window_) {
        HwHal::Get().irq_set_coalesce_ex(target, now_tick);
        irq_window_ = target;
        irq_last_change_tick_ = now_tick;
    }
}

void DiskManager::StepDisks() {
    int now_tick = callbacks_ ? callbacks_->GetCurrentTick() : 0;
    RefreshHardwarePressure(now_tick);
    int gap = -1;
    int done_disk = -1;
    for (size_t i = 0; i < disks_.size(); ++i) {
        DiskRequest done;
        if (disks_[i]->StepTick(done)) {
            done_disk = static_cast<int>(i);
            if (HwHal::IsReady()) {
                int irq_c = HwHal::Get().irq_on_io_complete(now_tick);
                if (irq_c > 0 && callbacks_) callbacks_->OnHardwareIrqCycles(irq_c);
            }
            if (irq_last_completion_tick_ >= 0) gap = now_tick - irq_last_completion_tick_;
            irq_last_completion_tick_ = now_tick;
            if (done.is_swap) {
                if (callbacks_) callbacks_->OnSwapInComplete(done.pid, done.swap_page, done.is_write);
            } else {
                if (callbacks_) callbacks_->OnProcessWakeup(done.pid, true);
            }
        }
    }
    bool cross_disk = false;
    if (done_disk >= 0 && done_disk < 2) {
        last_done_tick_[done_disk] = now_tick;
        int other = 1 - done_disk;
        /* 另一块盘在 16 tick 内也有完成 -> 异构双盘并发中断流 */
        cross_disk = (last_done_tick_[other] >= 0 && now_tick - last_done_tick_[other] <= 16);
    }
    AdaptIrqCoalescing(now_tick, gap, done_disk, cross_disk);
}

bool DiskManager::RequestDiskIO(int pid, int disk_id, int track, bool is_write) {
    if (disk_id < 0 || disk_id >= static_cast<int>(disks_.size())) return false;
    disks_[disk_id]->SubmitRequest(DiskRequest(pid, track, false, -1, is_write));
    if (callbacks_) callbacks_->OnProcessBlocked(pid, STATE_BLOCKED_IO);
    return true;
}

bool DiskManager::RequestSwapIn(int pid, int page_no, bool is_write) {
    if (disks_.empty()) return false;
    int now_tick = callbacks_ ? callbacks_->GetCurrentTick() : 0;
    RefreshHardwarePressure(now_tick);
    /* 对换区逻辑磁道保持在 150~197；物理通道由热节流分流策略选择 */
    int swap_track = 150 + ((pid * 7 + page_no * 5) % 48);
    int target_disk = SelectSwapDisk(swap_track, now_tick);
    disks_[target_disk]->SubmitRequest(DiskRequest(pid, swap_track, true, page_no, is_write));
    if (callbacks_) callbacks_->OnProcessBlocked(pid, STATE_BLOCKED_PF);
    return true;
}

bool DiskManager::AllocateBlocks(int pid, int disk_id, int count) {
    if (disk_id < 0 || disk_id >= static_cast<int>(disks_.size())) return false;
    return !disks_[disk_id]->AllocateBlocks(pid, count).empty();
}

bool DiskManager::FreeBlock(int disk_id, int blk_id) {
    if (disk_id < 0 || disk_id >= static_cast<int>(disks_.size())) return false;
    return disks_[disk_id]->FreeBlock(blk_id);
}

void DiskManager::RemoveProcessFromAllDisks(int pid) {
    for (size_t i = 0; i < disks_.size(); ++i) disks_[i]->RemoveProcess(pid);
}

long long DiskManager::GetTotalSeekAllDisks() const {
    long long s = 0;
    for (size_t i = 0; i < disks_.size(); ++i) s += disks_[i]->GetTotalSeek();
    return s;
}

int DiskManager::CountUsedBlocksAllDisks() const {
    int used = 0;
    for (size_t i = 0; i < disks_.size(); ++i) used += disks_[i]->GetUsedBlockCount();
    return used;
}

bool DiskManager::IsDiskBusy(int disk_id) const {
    if (disk_id < 0 || disk_id >= static_cast<int>(disks_.size())) return false;
    return !disks_[disk_id]->IsIdle();
}

bool DiskManager::HasActiveDiskIO() const {
    for (size_t i = 0; i < disks_.size(); ++i) {
        if (!disks_[i]->IsIdle()) return true;
    }
    return false;
}

void DiskManager::PrintDiskSnapshot() const {
    for (size_t i = 0; i < disks_.size(); ++i) disks_[i]->PrintStatus();
}

} // namespace minios

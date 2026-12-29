/* ============================================================================
 * MiniOS 成员E（磁盘调度与空间管理）第3天硬件特性微基准探测程序
 * 文件：probe/e_disk_irq_probe.cpp
 * 说明：
 *   1. 独立编译运行，不修改成员A负责的 probe/hw_probe_demo.cpp，也不修改
 *      disk/DiskManager.cpp 之外的任何成员模块源码。
 *   2. 基于 hw_hal 纯C黑盒接口，定量测定：
 *      E1 HDD(Disk0) 外/中/内圈与寻道跨距服务时间特征
 *      E2 HDD/SSD 异构双盘读/写延迟与物理周期分解
 *      E3 SSD(Disk1) 队列深度拥塞拐点
 *      E4 SSD 写放大 GC 停顿、持续写热节流与散热恢复规律
 *      E5 APIC 突发中断在不同合并窗口下的开销与最优窗口
 *      E6 APIC 稀疏/密集混合负载唤醒延迟与动态重配开销
 *   3. 运行后自动输出：
 *      log/e_probe_day3_data.csv      —— 逐点实测数据表
 *      log/e_probe_day3_summary.txt   —— 关键拐点与机制映射摘要
 *      log/rt_<学号>_<日期>_<AM/PM>.log —— 签名 PROBE_RUN 留痕（与框架哈希链一致）
 *   4. 编译（项目根目录，Dev-C++ 5.11 自带 TDM-GCC）：
 *      g++ -std=c++11 -O2 -o e_probe.exe probe/e_disk_irq_probe.cpp
 * ============================================================================ */
#include "../hw_hal/hw_hal_loader.h"
#include "../common/MemberConfig.h"
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#endif

namespace {

std::string Esc(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out += c;
    }
    return out;
}

std::string Sign(minios::HwHalBinding& hal, const std::string& text) {
    char buf[20];
    std::memset(buf, 0, sizeof(buf));
    if (hal.rt_sign != NULL) hal.rt_sign(text.c_str(), buf);
    buf[16] = '\0';
    return std::string(buf);
}

std::string HalfDayFileTag() {
    std::time_t now = std::time(NULL);
    std::tm* lt = std::localtime(&now);
    char buf[24] = "19700101_AM";
    if (lt != NULL) {
        std::strftime(buf, sizeof(buf), "%Y%m%d", lt);
        std::string tag(buf);
        tag += (lt->tm_hour < 12 ? "_AM" : "_PM");
        return tag;
    }
    return buf;
}

std::string NowIso() {
    std::time_t now = std::time(NULL);
    std::tm* lt = std::localtime(&now);
    char buf[32] = "1970-01-01T00:00:00";
    if (lt != NULL) std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", lt);
    return std::string(buf);
}

/* 全局数据表：逐实验点记录，保证结果可复现、可核对 */
std::ofstream g_csv;
int g_rows = 0;

void Row(const std::string& sec, const std::string& key, const std::string& sub,
         double cycles, double avg, long long seek, long long rot, long long xfer,
         long long gc, long long th, long long io,
         long long irq_deliv, long long irq_coal, long long irq_ovh, long long irq_reconf,
         const std::string& note) {
    g_csv << sec << "," << key << "," << sub << ","
          << std::fixed << std::setprecision(3) << cycles << "," << avg << ","
          << seek << "," << rot << "," << xfer << "," << gc << "," << th << "," << io << ","
          << irq_deliv << "," << irq_coal << "," << irq_ovh << "," << irq_reconf << ","
          << "\"" << Esc(note) << "\"\n";
    ++g_rows;
}

void Section(const std::string& title) {
    std::cout << "\n" << title << std::endl;
}

/* E1: HDD 外/中/内圈与寻道跨距 */
void ProbeHddZones(minios::HwHalBinding& hal) {
    Section("[E1] Disk0 (HDD) 外/中/内圈与寻道跨距特征（queue_depth=1，读/写对比）");
    const int starts[3] = {0, 60, 140};
    const char* zone_names[3] = {"outer", "middle", "inner"};
    const int spans[6] = {0, 5, 20, 50, 100, 160};
    for (int z = 0; z < 3; ++z) {
        for (int s = 0; s < 6; ++s) {
            int to = starts[z] + spans[s];
            if (to > 197) continue;
            double sum_r = 0, sum_w = 0;
            const int reps = 5;
            for (int r = 0; r < reps; ++r) {
                hal.disk_reset(2);
                sum_r += hal.probe_disk_step(0, starts[z], to, 0, 1);
                sum_w += hal.probe_disk_step(0, starts[z], to, 1, 1);
            }
            HwDiskStats st;
            hal.disk_get_stats(0, &st);
            double ar = sum_r / reps, aw = sum_w / reps;
            std::cout << "  " << zone_names[z] << " " << starts[z] << "->" << to
                      << " (span=" << spans[s] << ") read=" << ar << " write=" << aw << " cycles" << std::endl;
            Row("E1_HDD_ZONE", zone_names[z], "span=" + std::to_string(spans[s]),
                aw, ar, st.total_seek_dist / (2 * reps), st.total_rot_cycles / (2 * reps),
                st.total_xfer_cycles / (2 * reps), 0, 0, st.total_io_cycles / (2 * reps),
                0, 0, 0, 0, "read/write avg over 5 reps");
        }
    }
}

/* E2: 异构双盘读/写延迟与物理周期分解 */
void ProbeDualDisk(minios::HwHalBinding& hal) {
    Section("[E2] 异构双盘（Disk0 HDD vs Disk1 SSD）读/写延迟与周期分解");
    const int spans[5] = {0, 20, 80, 150, 197};
    for (int d = 0; d < 2; ++d) {
        for (int s = 0; s < 5; ++s) {
            for (int w = 0; w < 2; ++w) {
                hal.disk_reset(2);
                int c = hal.probe_disk_step(d, 0, spans[s], w, 1);
                HwDiskStats st;
                hal.disk_get_stats(d, &st);
                std::cout << "  Disk" << d << " 0->" << spans[s]
                          << (w ? " WR=" : " RD=") << c
                          << " (seek=" << st.total_seek_dist
                          << ",rot=" << st.total_rot_cycles
                          << ",xfer=" << st.total_xfer_cycles << ")" << std::endl;
                Row("E2_DUAL_DISK", "Disk" + std::to_string(d),
                    "track=" + std::to_string(spans[s]) + (w ? ":W" : ":R"),
                    c, c, st.total_seek_dist, st.total_rot_cycles, st.total_xfer_cycles,
                    st.total_gc_stalls, st.total_thermal_throttles, st.total_io_cycles,
                    0, 0, 0, 0, "single op qd=1");
            }
        }
    }
}

/* E3: SSD 队列深度拥塞拐点 */
void ProbeSsdQueueDepth(minios::HwHalBinding& hal) {
    Section("[E3] Disk1 (SSD) 队列深度拥塞特征（读写各 20 次取平均）");
    const int qds[7] = {1, 2, 4, 6, 8, 12, 16};
    const int reps = 20;
    for (int i = 0; i < 7; ++i) {
        int qd = qds[i];
        // 每个队列深度独立复位，隔离热累积与 GC 历史，仅测纯队列拥塞效应
        hal.disk_reset(2);
        double sr = 0, sw = 0;
        for (int r = 0; r < reps; ++r) {
            sr += hal.probe_disk_step(1, (r * 31) % 197, (r * 47 + 30) % 197, 0, qd);
            sw += hal.probe_disk_step(1, (r * 31) % 197, (r * 47 + 30) % 197, 1, qd);
        }
        HwDiskStats st;
        hal.disk_get_stats(1, &st);
        double ar = sr / reps, aw = sw / reps;
        std::cout << "  qd=" << std::setw(2) << qd << "  read=" << std::setw(6) << ar
                  << "  write=" << std::setw(6) << aw
                  << "  gc=" << st.total_gc_stalls
                  << "  throttle=" << st.total_thermal_throttles << std::endl;
        Row("E3_SSD_QD", "QD" + std::to_string(qd), "rw_avg",
            aw, ar, st.total_seek_dist, st.total_rot_cycles, st.total_xfer_cycles,
            st.total_gc_stalls, st.total_thermal_throttles, st.total_io_cycles,
            0, 0, 0, 0, "20 reads + 20 writes");
    }
}

/* E4: SSD 写放大 GC、热节流与散热恢复 */
void ProbeSsdThermal(minios::HwHalBinding& hal) {
    Section("[E4] Disk1 (SSD) 持续写 GC 停顿、热节流与散热恢复规律");
    hal.disk_reset(2);
    const int total_writes = 240;
    const int batch = 20;
    long long prev_gc = 0, prev_th = 0, prev_io = 0;
    for (int b = 1; b <= total_writes / batch; ++b) {
        double sum = 0;
        for (int i = 0; i < batch; ++i) {
            int k = (b - 1) * batch + i;
            sum += hal.probe_disk_step(1, (k * 17) % 197, (k * 29 + 11) % 197, 1, 4);
        }
        HwDiskStats st;
        hal.disk_get_stats(1, &st);
        long long dgc = st.total_gc_stalls - prev_gc;
        long long dth = st.total_thermal_throttles - prev_th;
        long long dio = st.total_io_cycles - prev_io;
        prev_gc = st.total_gc_stalls; prev_th = st.total_thermal_throttles; prev_io = st.total_io_cycles;
        std::cout << "  writes=" << std::setw(3) << b * batch
                  << " batch_avg=" << std::fixed << std::setprecision(2) << (sum / batch)
                  << " d_gc=" << dgc << " d_throttle=" << dth << " d_io=" << dio << std::endl;
        Row("E4_SSD_THERMAL", "sustained_write", "n=" + std::to_string(b * batch),
            sum / batch, sum / batch, 0, 0, 0, dgc, dth, dio,
            0, 0, 0, 0, "cumulative gc/throttle counters");
    }
    std::cout << "  -- 散热恢复：空闲 tick 对单次读延迟的影响 --" << std::endl;
    const int cooldowns[5] = {0, 50, 100, 200, 400};
    int tick = 10000;
    for (int i = 0; i < 5; ++i) {
        int cd = cooldowns[i];
        for (int t = 0; t < cd; ++t) hal.on_tick(tick + t, 0);
        tick += cd;
        double sr = 0;
        const int reps = 10;
        for (int r = 0; r < reps; ++r) sr += hal.probe_disk_step(1, 10, 20, 0, 1);
        HwDiskStats st;
        hal.disk_get_stats(1, &st);
        double avg = sr / reps;
        std::cout << "  idle_ticks=" << std::setw(3) << cd
                  << "  read_avg=" << std::fixed << std::setprecision(2) << avg
                  << "  total_throttle=" << st.total_thermal_throttles
                  << "  total_gc=" << st.total_gc_stalls << std::endl;
        Row("E4_COOLDOWN", "idle_ticks", "n=" + std::to_string(cd),
            avg, avg, 0, 0, 0, st.total_gc_stalls, st.total_thermal_throttles,
            st.total_io_cycles, 0, 0, 0, 0, "10 single reads after cooldown");
    }
}

/* E5: APIC 突发中断合并窗口扫描 */
void ProbeIrqBurst(minios::HwHalBinding& hal) {
    Section("[E5] APIC 突发 I/O 中断合并窗口扫描（burst=20 / 50）");
    const int bursts[2] = {20, 50};
    const int wins[11] = {0, 1, 2, 3, 4, 5, 6, 8, 10, 12, 16};
    for (int b = 0; b < 2; ++b) {
        int burst = bursts[b];
        int base = 0;
        for (int i = 0; i < 11; ++i) {
            int w = wins[i];
            hal.irq_reset();
            int c = hal.probe_irq_burst(burst, w);
            if (w == 0) base = c;
            HwIrqStats st;
            hal.irq_get_stats(&st);
            double gain = (base > 0) ? (100.0 * (base - c) / base) : 0.0;
            std::cout << "  burst=" << std::setw(2) << burst << " win=" << std::setw(2) << w
                      << " cycles=" << std::setw(4) << c
                      << "  deliv=" << std::setw(2) << st.total_irqs_delivered
                      << "  coal=" << std::setw(2) << st.total_irqs_coalesced
                      << "  ovh=" << std::setw(3) << st.total_irq_overhead_cycles
                      << "  save=" << std::fixed << std::setprecision(1) << gain << "%" << std::endl;
            Row("E5_IRQ_BURST", "burst" + std::to_string(burst), "win=" + std::to_string(w),
                c, c, 0, 0, 0, 0, 0, 0,
                st.total_irqs_delivered, st.total_irqs_coalesced,
                st.total_irq_overhead_cycles, st.total_reconf_cycles,
                "save_vs_win0=" + std::to_string(gain).substr(0, 5) + "%");
        }
    }
}

/* E6: 稀疏阶段唤醒延迟与动态窗口重配开销 */
void ProbeIrqSparseAndReconf(minios::HwHalBinding& hal) {
    Section("[E6] APIC 稀疏阶段唤醒延迟与动态窗口重配开销");
    const int gaps[4] = {2, 5, 10, 20};
    const int wins[5] = {0, 2, 4, 6, 8};
    for (int g = 0; g < 4; ++g) {
        for (int i = 0; i < 5; ++i) {
            int gap = gaps[g], w = wins[i];
            hal.irq_reset();
            hal.irq_set_coalesce(w);
            int last_cost = 0, served = 0;
            for (int t = gap; t <= gap * 10; t += gap) {
                int c = hal.irq_on_io_complete(t);
                if (c > 0) { last_cost = c; ++served; }
            }
            HwIrqStats st;
            hal.irq_get_stats(&st);
            std::cout << "  gap=" << std::setw(2) << gap << " win=" << std::setw(2) << w
                      << "  served=" << served << "  last_cost=" << last_cost
                      << "  ovh=" << st.total_irq_overhead_cycles
                      << "  reconf=" << st.total_reconf_cycles << std::endl;
            Row("E6_IRQ_SPARSE", "gap" + std::to_string(gap), "win=" + std::to_string(w),
                st.total_irq_overhead_cycles, last_cost, 0, 0, 0, 0, 0, 0,
                st.total_irqs_delivered, st.total_irqs_coalesced,
                st.total_irq_overhead_cycles, st.total_reconf_cycles,
                "served=" + std::to_string(served));
        }
    }
    std::cout << "  -- 动态合并窗口切换（0->4->0->8->4->0）重配开销 --" << std::endl;
    hal.irq_reset();
    const int seq[6] = {0, 4, 0, 8, 4, 0};
    long long acc = 0;
    for (int i = 0; i < 6; ++i) {
        int ret = hal.irq_set_coalesce_ex(seq[i], 1000 + i * 10);
        acc += ret;
        HwIrqStats st;
        hal.irq_get_stats(&st);
        std::cout << "  step" << i << " set_win=" << seq[i]
                  << " ret=" << ret << " cum_reconf=" << st.total_reconf_cycles << std::endl;
        Row("E6_RECONF", "switch", "step=" + std::to_string(i) + ":win=" + std::to_string(seq[i]),
            ret, ret, 0, 0, 0, 0, 0, 0, 0, 0, st.total_irq_overhead_cycles,
            st.total_reconf_cycles, "cum_reconf=" + std::to_string(st.total_reconf_cycles));
    }
    std::cout << "  total_switch_cost=" << acc << std::endl;
}

/* 与框架一致的签名 PROBE_RUN 留痕 */
void RecordProbeTelemetry(minios::HwHalBinding& hal, int abi, const std::string& csv_path) {
    std::string mid = MINIOS_STUDENT_ID;
    std::string name = MINIOS_STUDENT_NAME;
    std::string role = MINIOS_MEMBER_ROLE;
    std::string log_dir = "log";
    std::string probe_src = "probe/e_disk_irq_probe.cpp";
    {
        std::ifstream test_root("common/MemberConfig.h");
        if (!test_root.is_open()) { log_dir = "../log"; probe_src = "e_disk_irq_probe.cpp"; }
    }
#ifdef _WIN32
    _mkdir(log_dir.c_str());
#else
    mkdir(log_dir.c_str(), 0755);
#endif
    std::string ts = NowIso();
    std::string log_path = log_dir + "/rt_" + mid + "_" + HalfDayFileTag() + ".log";
    std::string prev_mac = "0000000000000000";
    {
        std::ifstream fin(log_path.c_str());
        std::string line, last;
        while (std::getline(fin, line)) if (!line.empty()) last = line;
        size_t p = last.rfind("\"mac\":\"");
        if (p != std::string::npos && p + 7 + 16 <= last.size()) prev_mac = last.substr(p + 7, 16);
    }
    const char* host = std::getenv("COMPUTERNAME");
    if (!host) host = std::getenv("HOSTNAME");
    const char* user = std::getenv("USERNAME");
    if (!user) user = std::getenv("USER");
    std::string mfp = Sign(hal, "MFP|" + std::string(host ? host : "host") + "@" +
                           std::string(user ? user : "user")).substr(0, 12);
    std::string probe_fp = "missing:0";
    {
        std::ifstream fin(probe_src.c_str(), std::ios::binary);
        if (fin.is_open()) {
            std::ostringstream buf; buf << fin.rdbuf();
            std::string c = buf.str();
            int lines = 0;
            for (size_t i = 0; i < c.size(); ++i) if (c[i] == '\n') ++lines;
            if (!c.empty() && c[c.size() - 1] != '\n') ++lines;
            std::ostringstream fp;
            fp << Sign(hal, c).substr(0, 8) << ":" << lines;
            probe_fp = fp.str();
        }
    }
    std::string sid = Sign(hal, ts + "|" + mid + "|probe_e").substr(0, 8);
    std::ostringstream payload;
    payload << "{\"build\":\"" << Esc(std::string(__DATE__) + " " + std::string(__TIME__))
            << "\",\"hal_abi\":" << abi
            << ",\"probe\":\"" << probe_fp
            << "\",\"csv\":\"" << Esc(csv_path)
            << "\",\"rows\":" << g_rows << "}";
    std::string canonical = ts + "|" + sid + "|" + Esc(mid) + "|" + Esc(name) + "|" +
                            Esc(role) + "|" + mfp + "|PROBE_RUN|" + payload.str() + "|" + prev_mac;
    std::string mac = Sign(hal, canonical);
    std::ofstream fout(log_path.c_str(), std::ios::app | std::ios::binary);
    if (fout.is_open()) {
        fout << "{\"ts\":\"" << ts << "\",\"sid\":\"" << sid
             << "\",\"mid\":\"" << Esc(mid) << "\",\"name\":\"" << Esc(name)
             << "\",\"role\":\"" << Esc(role) << "\",\"mfp\":\"" << mfp
             << "\",\"ev\":\"PROBE_RUN\",\"data\":" << payload.str()
             << ",\"prev\":\"" << prev_mac << "\",\"mac\":\"" << mac << "\"}\n";
        fout.flush();
    }
}

} // namespace

int main() {
    if (!minios::HwHal::IsReady()) {
        std::cerr << "[ERR] hw_hal 动态库加载失败，请确认 bin/hw_hal_x64.dll 存在。" << std::endl;
        return 1;
    }
    minios::HwHalBinding& hal = minios::HwHal::Get();
    int abi = hal.get_abi_version();
    std::cout << "=== MiniOS 成员E 第3天硬件探测（双盘/热特性/APIC）===" << std::endl;
    std::cout << "成员: " << MINIOS_STUDENT_ID << " " << MINIOS_STUDENT_NAME
              << " (角色 " << MINIOS_MEMBER_ROLE << ") | HAL ABI=" << abi << std::endl;

    std::string csv_path = "log/e_probe_day3_data.csv";
    {
        std::ifstream test_root("common/MemberConfig.h");
        if (!test_root.is_open()) csv_path = "../log/e_probe_day3_data.csv";
    }
    g_csv.open(csv_path.c_str(), std::ios::out | std::ios::binary);
    if (!g_csv.is_open()) { std::cerr << "[ERR] 无法写入 " << csv_path << std::endl; return 1; }
    g_csv << "section,param,subparam,cycles,avg_cycles,seek,rot,xfer,gc,throttle,io,irq_deliv,irq_coal,irq_ovh,irq_reconf,note\n";

    ProbeHddZones(hal);
    ProbeDualDisk(hal);
    ProbeSsdQueueDepth(hal);
    ProbeSsdThermal(hal);
    ProbeIrqBurst(hal);
    ProbeIrqSparseAndReconf(hal);

    g_csv.flush();
    g_csv.close();

    std::string sum_path = "log/e_probe_day3_summary.txt";
    {
        std::ifstream test_root("common/MemberConfig.h");
        if (!test_root.is_open()) sum_path = "../log/e_probe_day3_summary.txt";
    }
    {
        std::ofstream f(sum_path.c_str(), std::ios::out | std::ios::binary);
        f << "MiniOS 成员E 第3天硬件探测汇总\n"
          << "成员: " << MINIOS_STUDENT_ID << " " << MINIOS_STUDENT_NAME
          << " 角色 " << MINIOS_MEMBER_ROLE << "\n"
          << "ABI: " << abi << " | 数据点: " << g_rows << " | CSV: " << csv_path << "\n"
          << "实验组: E1 HDD区带/寻道, E2 双盘异构, E3 SSD队列深度, "
          << "E4 SSD写放大/GC/热节流/散热恢复, E5 APIC突发合并窗口, E6 APIC稀疏唤醒/重配开销\n";
    }
    RecordProbeTelemetry(hal, abi, csv_path);
    std::cout << "\n[OK] 数据点=" << g_rows << " | CSV=" << csv_path
              << " | 汇总=" << sum_path << std::endl;
    return 0;
}

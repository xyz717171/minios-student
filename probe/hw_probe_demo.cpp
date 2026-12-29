/* ============================================================================
 * MiniOS 硬件特性探测实验示例程序（学生可在此基础上扩展完整探测脚本）
 * 说明：调用 hw_hal 提供的黑盒硬件接口，实测底层 MMU/TLB/DRAM、异构磁盘与
 *       中断控制器的真实延迟特性，为操作系统内核调优提供定量实验依据。
 *       每次运行会自动向 log/ 目录下的个人日志文件追加签名探测记录。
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

std::string EscapeJsonStr(const std::string& s) {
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

std::string SignHal(minios::HwHalBinding& hal, const std::string& text) {
    char buf[20];
    std::memset(buf, 0, sizeof(buf));
    if (hal.rt_sign != NULL) {
        hal.rt_sign(text.c_str(), buf);
        buf[16] = '\0';
        return std::string(buf);
    }
    return "0000000000000000";
}


bool ValidateProbeIdentity() {
    std::string id = MINIOS_STUDENT_ID;
    std::string name = MINIOS_STUDENT_NAME;
    std::string role = MINIOS_MEMBER_ROLE;
    if (id.empty() || id.size() < 6 || id == "20240000" || id == "unknown" ||
        name.empty() || name == "张三" || name == "请填写本人姓名" ||
        (role != "A" && role != "B" && role != "C" && role != "D" && role != "E")) {
        std::cerr << "[ERR] 请先修改 common/MemberConfig.h 中的本人学号、姓名与分工角色(A~E)并重新编译后再运行探测程序！" << std::endl;
        return false;
    }
    const char* home = std::getenv("USERPROFILE");
    if (!home) home = std::getenv("HOME");
    if (home && home[0] != '\0') {
        std::string cache_path = std::string(home) + "/.minios_owner";
        std::ifstream fin(cache_path.c_str());
        if (fin.is_open()) {
            std::string saved;
            std::getline(fin, saved);
            size_t p1 = saved.find('|');
            if (p1 != std::string::npos) {
                std::string saved_id = saved.substr(0, p1);
                if (!saved_id.empty() && saved_id != id) {
                    std::cerr << "[WARN] 本机历史身份为 " << saved_id << "，当前工程为 " << id << " " << name
                              << "；若刚拷贝队友代码，请先改回本人信息后重编译！" << std::endl;
                }
            }
        } else {
            std::ofstream fout(cache_path.c_str());
            if (fout.is_open()) {
                fout << id << "|" << name << "|" << role << "\n";
            }
        }
    }
    return true;
}

void RecordProbeTelemetry(minios::HwHalBinding& hal, int abi_ver) {
    std::string mid = MINIOS_STUDENT_ID;
    std::string name = MINIOS_STUDENT_NAME;
    std::string role = MINIOS_MEMBER_ROLE;
    std::string build_ts = std::string(__DATE__) + " " + std::string(__TIME__);

    // 兼容从项目根目录或 probe/ 目录启动
    std::string log_dir = "log";
    std::string probe_src_path = "probe/hw_probe_demo.cpp";
    {
        std::ifstream test_root("common/MemberConfig.h");
        if (!test_root.is_open()) {
            log_dir = "../log";
            probe_src_path = "hw_probe_demo.cpp";
        }
    }
#ifdef _WIN32
    _mkdir(log_dir.c_str());
#else
    mkdir(log_dir.c_str(), 0755);
#endif

    std::time_t now = std::time(NULL);
    std::tm* lt = std::localtime(&now);
    char ts_buf[32] = "1970-01-01T00:00:00";
    char day_buf[24] = "19700101";
    std::string half = "_AM";
    if (lt != NULL) {
        std::strftime(ts_buf, sizeof(ts_buf), "%Y-%m-%dT%H:%M:%S", lt);
        std::strftime(day_buf, sizeof(day_buf), "%Y%m%d", lt);
        half = (lt->tm_hour < 12 ? "_AM" : "_PM");
    }
    std::string ts(ts_buf);
    std::string log_path = log_dir + "/rt_" + mid + "_" + std::string(day_buf) + half + ".log";

    // 读取前一条 mac 维持哈希链连续
    std::string prev_mac = "0000000000000000";
    {
        std::ifstream fin(log_path.c_str());
        std::string line, last;
        while (std::getline(fin, line)) {
            if (!line.empty()) last = line;
        }
        size_t pos = last.rfind("\"mac\":\"");
        if (pos != std::string::npos && pos + 7 + 16 <= last.size()) {
            prev_mac = last.substr(pos + 7, 16);
        }
    }

    // 计算机器指纹（与 KernelRuntime 一致）
    const char* host = std::getenv("COMPUTERNAME");
    if (!host) host = std::getenv("HOSTNAME");
    const char* user = std::getenv("USERNAME");
    if (!user) user = std::getenv("USER");
    std::string mfp = SignHal(hal, "MFP|" + std::string(host ? host : "host") + "@" + std::string(user ? user : "user")).substr(0, 12);

    // 计算探测源码指纹与行数
    std::string probe_fp = "missing:0";
    {
        std::ifstream pfin(probe_src_path.c_str(), std::ios::binary);
        if (pfin.is_open()) {
            std::ostringstream pbuf;
            pbuf << pfin.rdbuf();
            std::string content = pbuf.str();
            int lines = 0;
            for (size_t i = 0; i < content.size(); ++i) {
                if (content[i] == '\n') ++lines;
            }
            if (!content.empty() && content[content.size() - 1] != '\n') ++lines;
            std::ostringstream fp;
            fp << SignHal(hal, content).substr(0, 8) << ":" << lines;
            probe_fp = fp.str();
        }
    }

    std::string sid = SignHal(hal, ts + "|" + mid + "|probe").substr(0, 8);
    std::ostringstream payload;
    payload << "{\"build\":\"" << EscapeJsonStr(build_ts)
            << "\",\"hal_abi\":" << abi_ver
            << ",\"probe\":\"" << probe_fp << "\"}";

    std::string mid_esc = EscapeJsonStr(mid);
    std::string name_esc = EscapeJsonStr(name);
    std::string role_esc = EscapeJsonStr(role);
    std::string canonical = ts + "|" + sid + "|" + mid_esc + "|" + name_esc + "|" +
                            role_esc + "|" + mfp + "|PROBE_RUN|" + payload.str() + "|" + prev_mac;
    std::string mac = SignHal(hal, canonical);

    std::ofstream fout(log_path.c_str(), std::ios::app | std::ios::binary);
    if (fout.is_open()) {
        fout << "{\"ts\":\"" << ts << "\""
             << ",\"sid\":\"" << sid << "\""
             << ",\"mid\":\"" << mid_esc << "\""
             << ",\"name\":\"" << name_esc << "\""
             << ",\"role\":\"" << role_esc << "\""
             << ",\"mfp\":\"" << mfp << "\""
             << ",\"ev\":\"PROBE_RUN\""
             << ",\"data\":" << payload.str()
             << ",\"prev\":\"" << prev_mac << "\""
             << ",\"mac\":\"" << mac << "\"}\n";
        fout.flush();
    }
}

} // anonymous namespace

int main() {
    if (!ValidateProbeIdentity()) return 1;
    if (!minios::HwHal::IsReady()) {
        return 1;
    }
    minios::HwHalBinding& hal = minios::HwHal::Get();
    int abi_ver = hal.get_abi_version();
    std::cout << "=== MiniOS 硬件特性微基准探测示例 ===" << std::endl;
    std::cout << "成员: " << MINIOS_STUDENT_ID << " " << MINIOS_STUDENT_NAME
              << " (角色 " << MINIOS_MEMBER_ROLE << ") | HAL ABI Version: " << abi_ver << std::endl;

    /* 示例 1：探测连续访问不同数量页时的平均访存周期（可用于推断硬件 TLB 容量） */
    std::cout << "\n[探测 1] 不同工作集页数下的访存平均周期：" << std::endl;
    for (int ws = 2; ws <= 10; ws += 2) {
        hal.mmu_reset();
        hal.mmu_enable_asid(1);
        long long total = 0;
        const int rounds = 20;
        for (int r = 0; r < rounds; ++r) {
            for (int pg = 0; pg < ws; ++pg) {
                total += hal.probe_mem_step(1, pg, pg, 0);
            }
        }
        HwMmuStats st;
        hal.mmu_get_stats(&st);
        std::cout << "  工作集=" << ws << " 页 | 总完成时间=" << total
                  << " | TLB命中=" << st.tlb_hits << " | TLB未命中=" << st.tlb_misses << std::endl;
    }

    /* 示例 2：对比 Disk 0 与 Disk 1 在不同磁道与读写模式下的服务周期 */
    std::cout << "\n[探测 2] Disk 0 与 Disk 1 单次读操作服务周期示例：" << std::endl;
    hal.disk_reset(2);
    std::cout << "  Disk 0 (0 -> 20 读):  " << hal.probe_disk_step(0, 0, 20, 0, 1) << " cycles" << std::endl;
    std::cout << "  Disk 0 (0 -> 160 读): " << hal.probe_disk_step(0, 0, 160, 0, 1) << " cycles" << std::endl;
    std::cout << "  Disk 1 (0 -> 160 读): " << hal.probe_disk_step(1, 0, 160, 0, 1) << " cycles" << std::endl;

    /* 示例 3：探测中断风暴在不同合并窗口下的 CPU 中断开销 */
    std::cout << "\n[探测 3] 连续 20 次 I/O 完成中断开销对比：" << std::endl;
    std::cout << "  合并窗口=0: " << hal.probe_irq_burst(20, 0) << " cycles" << std::endl;
    std::cout << "  合并窗口=2: " << hal.probe_irq_burst(20, 2) << " cycles" << std::endl;
    std::cout << "\n提示：请扩展本程序，系统探测 DRAM 行缓冲冲突代价、Disk 0 外/中/内圈差异、Disk 1 连续写特性与 ASID 切换收益！" << std::endl;

    RecordProbeTelemetry(hal, abi_ver);
    return 0;
}

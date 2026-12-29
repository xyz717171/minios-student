#include "KernelRuntime.h"
#include "../hw_hal/hw_hal_loader.h"
#include <cstring>
#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#endif

#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <sstream>

// Teacher may override this secret key at compile time via -DMINIOS_RT_SECRET=\"...\"
// using tools/seal_student_lib.bat to produce an opaque pre-compiled lib/libkernel_rt.a.
#ifndef MINIOS_RT_SECRET
#define MINIOS_RT_SECRET "OS2026_DEFAULT_SEMESTER_KEY_CHANGE_ME"
#endif

namespace minios {

namespace {

// Self-contained RFC 6234 SHA-256 (C++11, zero external dependencies)
class Sha256 {
public:
    Sha256() { Reset(); }

    void Reset() {
        bitlen_ = 0;
        datalen_ = 0;
        state_[0] = 0x6a09e667u; state_[1] = 0xbb67ae85u;
        state_[2] = 0x3c6ef372u; state_[3] = 0xa54ff53au;
        state_[4] = 0x510e527fu; state_[5] = 0x9b05688cu;
        state_[6] = 0x1f83d9abu; state_[7] = 0x5be0cd19u;
    }

    void Update(const unsigned char* data, size_t len) {
        for (size_t i = 0; i < len; ++i) {
            data_[datalen_++] = data[i];
            if (datalen_ == 64) {
                Transform();
                bitlen_ += 512;
                datalen_ = 0;
            }
        }
    }

    void Final(unsigned char hash[32]) {
        size_t i = datalen_;
        if (datalen_ < 56) {
            data_[i++] = 0x80;
            while (i < 56) data_[i++] = 0x00;
        } else {
            data_[i++] = 0x80;
            while (i < 64) data_[i++] = 0x00;
            Transform();
            std::memset(data_, 0, 56);
        }
        bitlen_ += static_cast<uint64_t>(datalen_) * 8;
        for (int j = 0; j < 8; ++j) {
            data_[63 - j] = static_cast<unsigned char>((bitlen_ >> (j * 8)) & 0xffu);
        }
        Transform();
        for (int j = 0; j < 4; ++j) {
            for (int k = 0; k < 8; ++k) {
                hash[k * 4 + j] = static_cast<unsigned char>((state_[k] >> (24 - j * 8)) & 0xffu);
            }
        }
    }

private:
    unsigned char data_[64];
    size_t datalen_;
    uint64_t bitlen_;
    uint32_t state_[8];

    static inline uint32_t RotR(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

    void Transform() {
        static const uint32_t k[64] = {
            0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
            0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
            0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
            0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
            0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
            0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
            0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
            0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
        };
        uint32_t m[64];
        for (int i = 0; i < 16; ++i) {
            m[i] = (static_cast<uint32_t>(data_[i * 4]) << 24) |
                   (static_cast<uint32_t>(data_[i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(data_[i * 4 + 2]) << 8) |
                   (static_cast<uint32_t>(data_[i * 4 + 3]));
        }
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = RotR(m[i - 15], 7) ^ RotR(m[i - 15], 18) ^ (m[i - 15] >> 3);
            uint32_t s1 = RotR(m[i - 2], 17) ^ RotR(m[i - 2], 19) ^ (m[i - 2] >> 10);
            m[i] = m[i - 16] + s0 + m[i - 7] + s1;
        }
        uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
        uint32_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t S1 = RotR(e, 6) ^ RotR(e, 11) ^ RotR(e, 25);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t t1 = h + S1 + ch + k[i] + m[i];
            uint32_t S0 = RotR(a, 2) ^ RotR(a, 13) ^ RotR(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = S0 + maj;
            h = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        state_[0] += a; state_[1] += b; state_[2] += c; state_[3] += d;
        state_[4] += e; state_[5] += f; state_[6] += g; state_[7] += h;
    }
};

std::string BytesToHex(const unsigned char* bytes, size_t len) {
    std::ostringstream oss;
    for (size_t i = 0; i < len; ++i) {
        oss << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(bytes[i]);
    }
    return oss.str();
}

std::string Sha256Hex(const std::string& msg) {
    Sha256 ctx;
    ctx.Update(reinterpret_cast<const unsigned char*>(msg.data()), msg.size());
    unsigned char out[32];
    ctx.Final(out);
    return BytesToHex(out, 32);
}

std::string CurrentHalfDayTag() {
    std::time_t now = std::time(NULL);
    std::tm* lt = std::localtime(&now);
    char buf[24];
    if (lt != NULL) {
        std::strftime(buf, sizeof(buf), "%Y%m%d", lt);
        return std::string(buf) + (lt->tm_hour < 12 ? "_AM" : "_PM");
    }
    return "19700101_AM";
}

struct ModuleEntry {
    const char* key;
    const char* path;
};

static const ModuleEntry kTrackedModules[6] = {
    {"proc",  "proc/ProcessManager.cpp"},
    {"mem",   "mem/MemoryManager.cpp"},
    {"dev",   "dev/DeviceManager.cpp"},
    {"disk",  "disk/DiskManager.cpp"},
    {"kern",  "kernel/Kernel.cpp"},
    {"probe", "probe/hw_probe_demo.cpp"}
};

int CountLines(const std::string& content) {
    if (content.empty()) return 0;
    int lines = 0;
    for (size_t i = 0; i < content.size(); ++i) {
        if (content[i] == '\n') ++lines;
    }
    if (content[content.size() - 1] != '\n') ++lines;
    return lines;
}

bool ExtractModValue(const std::string& mods_json, const std::string& key,
                     std::string& out_val, int& out_lines) {
    std::string needle = "\"" + key + "\":\"";
    size_t pos = mods_json.find(needle);
    if (pos == std::string::npos) return false;
    pos += needle.size();
    size_t end = mods_json.find('"', pos);
    if (end == std::string::npos) return false;
    out_val = mods_json.substr(pos, end - pos);
    size_t colon = out_val.find(':');
    out_lines = (colon != std::string::npos) ? std::atoi(out_val.substr(colon + 1).c_str()) : 0;
    return true;
}

std::string SignWithHal(const std::string& canonical) {
    char mac_buf[20];
    std::memset(mac_buf, 0, sizeof(mac_buf));
    if (minios::HwHal::IsReady() && minios::HwHal::Get().rt_sign != NULL) {
        minios::HwHal::Get().rt_sign(canonical.c_str(), mac_buf);
        mac_buf[16] = '\0';
        return std::string(mac_buf);
    }
    return "0000000000000000";
}
} // anonymous namespace

void KernelRuntime::EnsureLogDir() {
#ifdef _WIN32
    _mkdir("log");
#else
    mkdir("log", 0755);
#endif
}

KernelRuntime::KernelRuntime(const std::string& member_id,
                             const std::string& member_name,
                             const std::string& member_role,
                             const std::string& build_ts)
    : member_id_(member_id.empty() ? "unknown" : member_id),
      member_name_(member_name),
      member_role_(member_role),
      build_ts_(build_ts),
      log_path_(member_id_ == "accept_grader"
                    ? "accept_grader_run.log"
                    : ("log/rt_" + member_id_ + "_" + CurrentHalfDayTag() + ".log")),
      session_id_(""),
      machine_fp_(GetMachineFingerprint()),
      prev_mac_("0000000000000000") {
    if (member_id_ != "accept_grader") {
        EnsureLogDir();
    }
    prev_mac_ = ReadLastMac();
}

KernelRuntime::~KernelRuntime() {}

std::string KernelRuntime::GetMachineFingerprint() {
    const char* host = std::getenv("COMPUTERNAME");
    if (!host) host = std::getenv("HOSTNAME");
    const char* user = std::getenv("USERNAME");
    if (!user) user = std::getenv("USER");
    std::string raw = std::string(host ? host : "host") + "@" + std::string(user ? user : "user");
    if (minios::HwHal::IsReady() && minios::HwHal::Get().rt_sign != NULL) {
        return SignWithHal("MFP|" + raw).substr(0, 12);
    }
    return Sha256Hex(raw).substr(0, 12);
}

std::string KernelRuntime::CurrentTimestamp() {
    std::time_t now = std::time(NULL);
    std::tm* lt = std::localtime(&now);
    char buf[32];
    if (lt != NULL) {
        std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", lt);
        return std::string(buf);
    }
    return "1970-01-01T00:00:00";
}

std::string KernelRuntime::EscapeJson(const std::string& s) {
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

std::string KernelRuntime::ReadLastMac() const {
    std::ifstream fin(log_path_.c_str());
    if (!fin.is_open()) return "0000000000000000";
    std::string line, last;
    while (std::getline(fin, line)) {
        if (!line.empty()) last = line;
    }
    size_t pos = last.rfind("\"mac\":\"");
    if (pos == std::string::npos) return "0000000000000000";
    pos += 7;
    if (pos + 16 <= last.size()) return last.substr(pos, 16);
    return "0000000000000000";
}

std::string KernelRuntime::ReadLastModsJson() const {
    std::ifstream fin(log_path_.c_str());
    if (!fin.is_open()) return "";
    std::string line, last_mods;
    while (std::getline(fin, line)) {
        size_t pos = line.find("\"mods\":{");
        if (pos != std::string::npos) {
            size_t start = pos + 7;
            size_t end = line.find('}', start);
            if (end != std::string::npos) {
                last_mods = line.substr(start, end - start + 1);
            }
        }
    }
    return last_mods;
}

std::string KernelRuntime::ComputeModulesSnapshot(std::string& out_mods_json,
                                                  int& out_total_lines) {
    std::ostringstream sig_oss;
    std::ostringstream json_oss;
    json_oss << "{";
    out_total_lines = 0;
    for (int i = 0; i < 6; ++i) {
        if (i > 0) json_oss << ",";
        std::ifstream fin(kTrackedModules[i].path, std::ios::binary);
        if (fin.is_open()) {
            std::ostringstream buf;
            buf << fin.rdbuf();
            std::string c = buf.str();
            int lines = CountLines(c);
            out_total_lines += lines;
            std::string h8 = Sha256Hex(c).substr(0, 8);
            sig_oss << kTrackedModules[i].key << "=" << h8 << ":" << lines << ";";
            json_oss << "\"" << kTrackedModules[i].key << "\":\"" << h8 << ":" << lines << "\"";
        } else {
            sig_oss << kTrackedModules[i].key << "=missing:0;";
            json_oss << "\"" << kTrackedModules[i].key << "\":\"missing:0\"";
        }
    }
    json_oss << "}";
    out_mods_json = json_oss.str();
    return Sha256Hex(sig_oss.str()).substr(0, 16);
}

std::string KernelRuntime::ComputeChangedModulesJson(const std::string& prev_mods_json,
                                                     const std::string& curr_mods_json,
                                                     int& out_line_delta) {
    out_line_delta = 0;
    if (prev_mods_json.empty()) {
        return "[]";
    }
    std::ostringstream arr;
    arr << "[";
    bool first = true;
    for (int i = 0; i < 6; ++i) {
        std::string key = kTrackedModules[i].key;
        std::string pv, cv;
        int pl = 0, cl = 0;
        bool has_p = ExtractModValue(prev_mods_json, key, pv, pl);
        bool has_c = ExtractModValue(curr_mods_json, key, cv, cl);
        if (has_p && has_c && pv != cv) {
            if (!first) arr << ",";
            arr << "\"" << key << "\"";
            first = false;
            out_line_delta += (cl - pl);
        }
    }
    arr << "]";
    return arr.str();
}

std::string KernelRuntime::ComputeWorkspaceSha256() {
    std::string mods_json;
    int total_lines = 0;
    return ComputeModulesSnapshot(mods_json, total_lines);
}

void KernelRuntime::WriteSignedEvent(const std::string& event_type, const std::string& payload_json) {
    std::ofstream fout(log_path_.c_str(), std::ios::app | std::ios::binary);
    if (!fout.is_open()) return;

    std::string ts = CurrentTimestamp();
    std::string mid_esc = EscapeJson(member_id_);
    std::string name_esc = EscapeJson(member_name_);
    std::string role_esc = EscapeJson(member_role_);
    std::string ev_esc = EscapeJson(event_type);

    std::string canonical = ts + "|" + session_id_ + "|" + mid_esc + "|" +
                            name_esc + "|" + role_esc + "|" + machine_fp_ + "|" +
                            ev_esc + "|" + payload_json + "|" + prev_mac_;
    std::string mac = SignWithHal(canonical);

    fout << "{\"ts\":\"" << ts << "\""
         << ",\"sid\":\"" << session_id_ << "\""
         << ",\"mid\":\"" << mid_esc << "\""
         << ",\"name\":\"" << name_esc << "\""
         << ",\"role\":\"" << role_esc << "\""
         << ",\"mfp\":\"" << machine_fp_ << "\""
         << ",\"ev\":\"" << ev_esc << "\""
         << ",\"data\":" << payload_json
         << ",\"prev\":\"" << prev_mac_ << "\""
         << ",\"mac\":\"" << mac << "\"}\n";
    fout.flush();
    prev_mac_ = mac;
}

void KernelRuntime::OnBoot(const std::string& mode,
                           const std::string& workload_name,
                           const std::string& trigger) {
    session_id_ = Sha256Hex(CurrentTimestamp() + member_id_ + machine_fp_ + workload_name).substr(0, 8);
    std::string prev_mods = ReadLastModsJson();
    std::string curr_mods;
    int total_lines = 0;
    std::string src_hash = ComputeModulesSnapshot(curr_mods, total_lines);
    int d_lines = 0;
    std::string changed_json = ComputeChangedModulesJson(prev_mods, curr_mods, d_lines);

    std::ostringstream payload;
    payload << "{\"mode\":\"" << EscapeJson(mode)
            << "\",\"trigger\":\"" << EscapeJson(trigger)
            << "\",\"wl\":\"" << EscapeJson(workload_name)
            << "\",\"build\":\"" << EscapeJson(build_ts_)
            << "\",\"src\":\"" << src_hash
            << "\",\"mods\":" << curr_mods
            << ",\"changed\":" << changed_json
            << ",\"d_lines\":" << d_lines << "}";
    WriteSignedEvent("BOOT", payload.str());
}

void KernelRuntime::OnWorkloadFinish(const std::string& workload_name, const BenchmarkMetrics& m) {
    std::ostringstream payload;
    payload << std::fixed << std::setprecision(2)
            << "{\"wl\":\"" << EscapeJson(workload_name)
            << "\",\"ticks\":" << m.total_ticks
            << ",\"procs\":" << m.completed_procs
            << ",\"avg_tat\":" << m.avg_turnaround
            << ",\"max_wtat\":" << m.max_weighted_turnaround
            << ",\"exec\":" << m.exec_cycles
            << ",\"mem\":" << m.mem_stall_cycles
            << ",\"irq\":" << m.irq_cycles
            << ",\"idle\":" << m.idle_io_cycles
            << ",\"tlb_miss\":" << m.tlb_miss_rate_pct
            << ",\"dram_conf\":" << m.dram_row_conflicts
            << ",\"ssd_gc\":" << m.hw_ssd_gc_stalls
            << ",\"throt\":" << m.hw_thermal_throttles
            << ",\"reconf\":" << m.irq_reconf_cycles
            << ",\"pf_rate\":" << m.fault_rate_pct
            << ",\"seek\":" << m.total_disk_seek
            << ",\"dl\":" << m.deadlocks_detected
            << ",\"skip\":" << m.skipped_instructions
            << ",\"leaks\":" << (m.leaked_frames + m.leaked_locks + m.leaked_disk_blocks)
            << ",\"src\":\"" << ComputeWorkspaceSha256() << "\"}";
    WriteSignedEvent("BENCH_DONE", payload.str());
}

void KernelRuntime::OnInteractiveCommand(int tick, const std::string& cmd) {
    std::ostringstream payload;
    payload << "{\"tick\":" << tick << ",\"cmd\":\"" << EscapeJson(cmd) << "\"}";
    WriteSignedEvent("CMD", payload.str());
}

void KernelRuntime::OnMilestoneNote(const std::string& note) {
    std::ostringstream payload;
    payload << "{\"note\":\"" << EscapeJson(note)
            << "\",\"src\":\"" << ComputeWorkspaceSha256() << "\"}";
    WriteSignedEvent("NOTE", payload.str());
}

void KernelRuntime::OnShutdown(int final_tick) {
    std::ostringstream payload;
    payload << "{\"final_tick\":" << final_tick << "}";
    WriteSignedEvent("SHUTDOWN", payload.str());
}

} // namespace minios

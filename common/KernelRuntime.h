#ifndef MINIOS_KERNEL_RUNTIME_H
#define MINIOS_KERNEL_RUNTIME_H

#include "Types.h"
#include <string>

namespace minios {

// Kernel runtime profiler & execution trace recorder.
// Automatically records build snapshots, per-module source evolution,
// workload runs, interactive debugging commands, and hardware benchmark metrics.
class KernelRuntime {
public:
    explicit KernelRuntime(const std::string& member_id,
                           const std::string& member_name = "",
                           const std::string& member_role = "",
                           const std::string& build_ts = "");
    ~KernelRuntime();

    void OnBoot(const std::string& mode,
                const std::string& workload_name,
                const std::string& trigger = "manual");
    void OnWorkloadFinish(const std::string& workload_name, const BenchmarkMetrics& m);
    void OnInteractiveCommand(int tick, const std::string& cmd);
    void OnMilestoneNote(const std::string& note);
    void OnShutdown(int final_tick);

private:
    std::string member_id_;
    std::string member_name_;
    std::string member_role_;
    std::string build_ts_;
    std::string log_path_;
    std::string session_id_;
    std::string machine_fp_;
    std::string prev_mac_;

    void WriteSignedEvent(const std::string& event_type, const std::string& payload_json);
    std::string ReadLastMac() const;
    std::string ReadLastModsJson() const;
    static std::string ComputeWorkspaceSha256();
    static std::string ComputeModulesSnapshot(std::string& out_mods_json,
                                              int& out_total_lines);
    static std::string ComputeChangedModulesJson(const std::string& prev_mods_json,
                                                 const std::string& curr_mods_json,
                                                 int& out_line_delta);
    static std::string GetMachineFingerprint();
    static std::string CurrentTimestamp();
    static std::string EscapeJson(const std::string& s);
    static void EnsureLogDir();
};

} // namespace minios

#endif // MINIOS_KERNEL_RUNTIME_H

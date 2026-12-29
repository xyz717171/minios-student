#ifndef MINIOS_HW_HAL_LOADER_H
#define MINIOS_HW_HAL_LOADER_H

#include "hw_hal.h"
#include <cstdlib>
#include <iostream>
#include <string>

#ifdef _WIN32
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <windows.h>
#else
  #include <dlfcn.h>
#endif

namespace minios {

struct HwHalBinding {
    bool loaded;
    bool attempted;
    pfn_hw_get_abi_version         get_abi_version;
    pfn_hw_has_teacher_regimes     has_teacher_regimes;
    pfn_hw_mmu_reset               mmu_reset;
    pfn_hw_mmu_enable_asid         mmu_enable_asid;
    pfn_hw_mmu_on_context_switch   mmu_on_context_switch;
    pfn_hw_mmu_access              mmu_access;
    pfn_hw_mmu_get_stats           mmu_get_stats;
    pfn_hw_disk_reset              disk_reset;
    pfn_hw_disk_calc_service_cycles disk_calc_service_cycles;
    pfn_hw_disk_get_stats          disk_get_stats;
    pfn_hw_irq_reset               irq_reset;
    pfn_hw_irq_set_coalesce        irq_set_coalesce;
    pfn_hw_irq_set_coalesce_ex     irq_set_coalesce_ex;
    pfn_hw_irq_on_io_complete      irq_on_io_complete;
    pfn_hw_irq_get_stats           irq_get_stats;
    pfn_hw_on_tick                 on_tick;
    pfn_hw_load_opaque_workload    load_opaque_workload;
    pfn_hw_probe_mem_step          probe_mem_step;
    pfn_hw_probe_disk_step         probe_disk_step;
    pfn_hw_probe_irq_burst         probe_irq_burst;
    pfn_hw_rt_sign                 rt_sign;
    pfn_hw_get_audit_stats         get_audit_stats;
    pfn_hw_acct_proc_spawn         acct_proc_spawn;
    pfn_hw_acct_proc_exit          acct_proc_exit;

    HwHalBinding() : loaded(false), attempted(false),
        get_abi_version(0), has_teacher_regimes(0),
        mmu_reset(0), mmu_enable_asid(0), mmu_on_context_switch(0), mmu_access(0), mmu_get_stats(0),
        disk_reset(0), disk_calc_service_cycles(0), disk_get_stats(0),
        irq_reset(0), irq_set_coalesce(0), irq_set_coalesce_ex(0), irq_on_io_complete(0), irq_get_stats(0), on_tick(0),
        load_opaque_workload(0),
        probe_mem_step(0), probe_disk_step(0), probe_irq_burst(0), rt_sign(0), get_audit_stats(0), acct_proc_spawn(0), acct_proc_exit(0) {}
};

class HwHal {
public:
    static HwHalBinding& Get() {
        static HwHalBinding inst;
        if (!inst.attempted) {
            LoadInternal(inst);
        }
        return inst;
    }

    static bool IsReady() {
        return Get().loaded;
    }

private:
    static void* OpenLib(std::string& out_tried) {
        const char* env_path = std::getenv("MINIOS_HAL_PATH");
#ifdef _WIN32
        if (env_path && env_path[0] != '\0') {
            HMODULE h = LoadLibraryA(env_path);
            if (h) return (void*)h;
            out_tried += env_path;
        }
        const char* arch_dll = (sizeof(void*) == 8) ? "hw_hal_x64.dll" : "hw_hal_x86.dll";
        const char* candidates[4] = {
            arch_dll,
            (sizeof(void*) == 8) ? "bin\\hw_hal_x64.dll" : "bin\\hw_hal_x86.dll",
            (sizeof(void*) == 8) ? "..\\bin\\hw_hal_x64.dll" : "..\\bin\\hw_hal_x86.dll",
            "hw_hal.dll"
        };
        for (int i = 0; i < 4; ++i) {
            HMODULE h = LoadLibraryA(candidates[i]);
            if (h) return (void*)h;
            if (!out_tried.empty()) out_tried += ", ";
            out_tried += candidates[i];
        }
        return 0;
#else
        if (env_path && env_path[0] != '\0') {
            void* h = dlopen(env_path, RTLD_NOW);
            if (h) return h;
            out_tried += env_path;
        }
        const char* candidates[4] = {
            "./libhw_hal.so",
            "./bin/libhw_hal.so",
            "../bin/libhw_hal.so",
            "libhw_hal.so"
        };
        for (int i = 0; i < 4; ++i) {
            void* h = dlopen(candidates[i], RTLD_NOW);
            if (h) return h;
            if (!out_tried.empty()) out_tried += ", ";
            out_tried += candidates[i];
        }
        return 0;
#endif
    }

    static void* ResolveSym(void* lib, const char* name) {
#ifdef _WIN32
        return (void*)GetProcAddress((HMODULE)lib, name);
#else
        return dlsym(lib, name);
#endif
    }

    static void LoadInternal(HwHalBinding& b) {
        b.attempted = true;
        std::string tried;
        void* lib = OpenLib(tried);
        if (!lib) {
            std::cerr << "[FATAL] 无法加载底层硬件抽象库 (" << tried << ")！" << std::endl;
            std::cerr << "        请确认 hw_hal_x64.dll / hw_hal_x86.dll 位于程序目录或 bin\\ 目录下。" << std::endl;
            return;
        }
        b.get_abi_version          = (pfn_hw_get_abi_version)ResolveSym(lib, "hw_get_abi_version");
        b.has_teacher_regimes      = (pfn_hw_has_teacher_regimes)ResolveSym(lib, "hw_has_teacher_regimes");
        b.mmu_reset                = (pfn_hw_mmu_reset)ResolveSym(lib, "hw_mmu_reset");
        b.mmu_enable_asid          = (pfn_hw_mmu_enable_asid)ResolveSym(lib, "hw_mmu_enable_asid");
        b.mmu_on_context_switch    = (pfn_hw_mmu_on_context_switch)ResolveSym(lib, "hw_mmu_on_context_switch");
        b.mmu_access               = (pfn_hw_mmu_access)ResolveSym(lib, "hw_mmu_access");
        b.mmu_get_stats            = (pfn_hw_mmu_get_stats)ResolveSym(lib, "hw_mmu_get_stats");
        b.disk_reset               = (pfn_hw_disk_reset)ResolveSym(lib, "hw_disk_reset");
        b.disk_calc_service_cycles = (pfn_hw_disk_calc_service_cycles)ResolveSym(lib, "hw_disk_calc_service_cycles");
        b.disk_get_stats           = (pfn_hw_disk_get_stats)ResolveSym(lib, "hw_disk_get_stats");
        b.irq_reset                = (pfn_hw_irq_reset)ResolveSym(lib, "hw_irq_reset");
        b.irq_set_coalesce         = (pfn_hw_irq_set_coalesce)ResolveSym(lib, "hw_irq_set_coalesce");
        b.irq_set_coalesce_ex      = (pfn_hw_irq_set_coalesce_ex)ResolveSym(lib, "hw_irq_set_coalesce_ex");
        b.irq_on_io_complete       = (pfn_hw_irq_on_io_complete)ResolveSym(lib, "hw_irq_on_io_complete");
        b.irq_get_stats            = (pfn_hw_irq_get_stats)ResolveSym(lib, "hw_irq_get_stats");
        b.on_tick                  = (pfn_hw_on_tick)ResolveSym(lib, "hw_on_tick");
        b.load_opaque_workload     = (pfn_hw_load_opaque_workload)ResolveSym(lib, "hw_load_opaque_workload");
        b.probe_mem_step           = (pfn_hw_probe_mem_step)ResolveSym(lib, "hw_probe_mem_step");
        b.probe_disk_step          = (pfn_hw_probe_disk_step)ResolveSym(lib, "hw_probe_disk_step");
        b.probe_irq_burst          = (pfn_hw_probe_irq_burst)ResolveSym(lib, "hw_probe_irq_burst");
        b.rt_sign                  = (pfn_hw_rt_sign)ResolveSym(lib, "hw_rt_sign");
        b.get_audit_stats          = (pfn_hw_get_audit_stats)ResolveSym(lib, "hw_get_audit_stats");
        b.acct_proc_spawn          = (pfn_hw_acct_proc_spawn)ResolveSym(lib, "hw_acct_proc_spawn");
        b.acct_proc_exit           = (pfn_hw_acct_proc_exit)ResolveSym(lib, "hw_acct_proc_exit");

        if (!b.get_abi_version || b.get_abi_version() != HW_HAL_ABI_VERSION) {
            std::cerr << "[FATAL] 硬件抽象库 ABI 版本不匹配！" << std::endl;
            return;
        }
        b.loaded = true;
    }
};

} // namespace minios

#endif /* MINIOS_HW_HAL_LOADER_H */

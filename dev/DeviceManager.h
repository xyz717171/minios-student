#ifndef MINIOS_DEVICE_MANAGER_H
#define MINIOS_DEVICE_MANAGER_H

#include "../common/Types.h"
#include <list>
#include <map>
#include <string>
#include <vector>

namespace minios {

struct DeviceJob {
    int pid;
    int duration;
    DeviceJob(int p = -1, int d = 1) : pid(p), duration(d < 1 ? 1 : d) {}
};

struct DeviceControlBlock {
    int dev_id;
    std::string name;
    DeviceType type;
    int active_pid;               // -1 if idle
    int remaining_ticks;          // Hardware timer for active job
    int spool_capacity;           // >0 for DEV_SPOOLING
    std::list<DeviceJob> spool_buffer;
    std::list<DeviceJob> wait_queue;

    DeviceControlBlock()
        : dev_id(0), name(""), type(DEV_EXCLUSIVE),
          active_pid(-1), remaining_ticks(0), spool_capacity(0) {}
};

struct ResourceLock {
    int res_id;
    int holder_pid;               // -1 if free
    std::list<int> wait_queue;

    ResourceLock() : res_id(0), holder_pid(-1) {}
};

class DeviceManager {
public:
    static const int MAX_RESOURCES = 8;

    explicit DeviceManager(IKernelCallbacks* callbacks);
    ~DeviceManager();

    // Advance all busy device hardware timers by 1 tick; fires wakeup interrupts on completion
    void StepDevices();

    bool RequestDevice(int pid, int dev_id, int duration);
    bool AcquireResource(int pid, int res_id);
    bool ReleaseResource(int pid, int res_id);
    bool DetectDeadlock(std::vector<int>& cycle_out) const;
    void ReleaseAllForProcess(int pid);

    int CountHeldLocks() const;
    bool HasActiveDevices() const;
    void PrintDeviceSnapshot() const;

private:
    IKernelCallbacks* callbacks_;
    std::vector<DeviceControlBlock> devices_;
    std::vector<ResourceLock> resources_;

    bool DfsDetectCycle(int node,
                        const std::map<int, std::vector<int> >& adj,
                        std::map<int, int>& color,
                        std::vector<int>& path,
                        std::vector<int>& cycle_out) const;
};

} // namespace minios

#endif // MINIOS_DEVICE_MANAGER_H

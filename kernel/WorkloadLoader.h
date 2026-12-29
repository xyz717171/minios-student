#ifndef MINIOS_WORKLOAD_LOADER_H
#define MINIOS_WORKLOAD_LOADER_H

#include "../common/Types.h"
#include <string>
#include <vector>

namespace minios {

struct WorkloadSuite {
    std::string name;
    SystemConfig config;
    std::vector<ProgramSpec> programs;
};

class WorkloadLoader {
public:
    static bool LoadFromFile(const std::string& path, WorkloadSuite& out_suite);
};

} // namespace minios

#endif // MINIOS_WORKLOAD_LOADER_H

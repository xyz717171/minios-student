#include "WorkloadLoader.h"
#include <fstream>
#include <iostream>
#include <sstream>

namespace minios {

bool WorkloadLoader::LoadFromFile(const std::string& path, WorkloadSuite& out_suite) {
    std::ifstream fin(path.c_str());
    if (!fin.is_open()) {
        std::cerr << "[ERR] Cannot open workload file: " << path << std::endl;
        return false;
    }

    out_suite.name = path;
    out_suite.programs.clear();

    std::string line;
    bool in_proc = false;
    ProgramSpec cur_proc;

    while (std::getline(fin, line)) {
        while (!line.empty() && (line[line.size() - 1] == '\r' || line[line.size() - 1] == ' ' || line[line.size() - 1] == '\t')) {
            line.erase(line.size() - 1);
        }
        if (line.empty() || line[0] == '#') continue;

        std::istringstream iss(line);
        std::string tok;
        iss >> tok;
        if (tok.empty()) continue;

        if (tok == "CONFIG") {
            unsigned int ram = 16384, psize = 4096;
            int ndisks = 2, sched = 1, repl = 0, disk = 0;
            iss >> ram >> psize >> ndisks >> sched >> repl >> disk;
            out_suite.config.ram_bytes = ram;
            out_suite.config.page_size = psize;
            out_suite.config.num_disks = ndisks;
            out_suite.config.sched_policy = (sched == 0) ? POLICY_RR : POLICY_MLFQ;
            out_suite.config.page_policy  = (repl == 1)  ? REPL_CLOCK : REPL_LRU;
            out_suite.config.disk_policy  = (disk == 1)  ? DISK_SSTF : DISK_SCAN;
        } else if (tok == "PROC") {
            cur_proc = ProgramSpec();
            iss >> cur_proc.name >> cur_proc.arrival_tick >> cur_proc.priority_hint;
            in_proc = true;
        } else if (tok == "ENDPROC") {
            if (in_proc) {
                out_suite.programs.push_back(cur_proc);
                in_proc = false;
            }
        } else if (in_proc) {
            int a1 = 0, a2 = 0;
            if (tok == "COMPUTE")        { iss >> a1; cur_proc.code.push_back(Instruction(OP_COMPUTE, a1, 0)); }
            else if (tok == "LOAD")      { iss >> a1; cur_proc.code.push_back(Instruction(OP_LOAD, a1, 0)); }
            else if (tok == "STORE")     { iss >> a1; cur_proc.code.push_back(Instruction(OP_STORE, a1, 0)); }
            else if (tok == "DISK_R")    { iss >> a1 >> a2; cur_proc.code.push_back(Instruction(OP_DISK_R, a1, a2)); }
            else if (tok == "DISK_W")    { iss >> a1 >> a2; cur_proc.code.push_back(Instruction(OP_DISK_W, a1, a2)); }
            else if (tok == "BLK_ALLOC") { iss >> a1 >> a2; cur_proc.code.push_back(Instruction(OP_BLK_ALLOC, a1, a2)); }
            else if (tok == "BLK_FREE")  { iss >> a1 >> a2; cur_proc.code.push_back(Instruction(OP_BLK_FREE, a1, a2)); }
            else if (tok == "DEV_REQ")   { iss >> a1 >> a2; cur_proc.code.push_back(Instruction(OP_DEV_REQ, a1, a2)); }
            else if (tok == "LOCK")      { iss >> a1; cur_proc.code.push_back(Instruction(OP_LOCK, a1, 0)); }
            else if (tok == "UNLOCK")    { iss >> a1; cur_proc.code.push_back(Instruction(OP_UNLOCK, a1, 0)); }
            else if (tok == "FORK")      { cur_proc.code.push_back(Instruction(OP_FORK, 0, 0)); }
            else if (tok == "WAIT")      { cur_proc.code.push_back(Instruction(OP_WAIT, 0, 0)); }
            else if (tok == "EXIT")      { cur_proc.code.push_back(Instruction(OP_EXIT, 0, 0)); }
        }
    }
    return !out_suite.programs.empty();
}

} // namespace minios

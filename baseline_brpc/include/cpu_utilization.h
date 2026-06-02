#ifndef CPU_UTILIZATION_H
#define CPU_UTILIZATION_H

#include <fstream>
#include <sstream>
#include <string>
#include <limits>
#include <cstdint>
#include <iostream>
#include <thread>

inline double calculate_cpu_utilization(uint64_t& last_total_time, uint64_t& last_process_time) {
    std::ifstream proc_stat("/proc/stat");
    std::ifstream self_stat("/proc/self/stat");

    if (!proc_stat.is_open() || !self_stat.is_open()) {
        return -1.0; // Error opening files
    }

    proc_stat.seekg(0);
    self_stat.seekg(0);

    std::string line;
    uint64_t user, nice, system, idle, iowait, irq, softirq, steal;
    uint64_t utime, stime;

    if (std::getline(proc_stat, line)) {
        std::istringstream iss(line);
        iss.ignore(5, ' '); // Skip "cpu"
        iss >> user >> nice >> system >> idle >> iowait >> irq >> softirq >> steal;
    } else {
        return -1.0; // Error reading /proc/stat
    }

    if (std::getline(self_stat, line)) {
        std::istringstream iss(line);
        for (int i = 0; i < 13; ++i) {
            iss.ignore(std::numeric_limits<std::streamsize>::max(), ' ');
        }
        iss >> utime >> stime;
    } else {
        return -1.0; // Error reading /proc/self/stat
    }

    uint64_t total_time = user + nice + system + idle + iowait + irq + softirq + steal;
    uint64_t process_time = utime + stime;

    double utilization = 0.0;
    if (last_total_time > 0 && last_process_time > 0) {
        uint64_t total_delta = total_time - last_total_time;
        uint64_t process_delta = process_time - last_process_time;
        if (total_delta > 0) {
            int num_cores = std::thread::hardware_concurrency();
            utilization = 100.0 * process_delta / (total_delta / num_cores);
        }
    }

    last_total_time = total_time;
    last_process_time = process_time;

    return utilization;
}

// Timer
class PerfTimer
{
public:
	PerfTimer() : tp_(std::chrono::high_resolution_clock::now()) {}
	void Reset()
	{
		tp_ = std::chrono::high_resolution_clock::now();
        std::cout << std::endl << "Timer is reset" << std::endl;
	}
	double GetDurationSec()
	{
		auto tt = std::chrono::high_resolution_clock::now();
		return std::chrono::duration_cast<std::chrono::duration<double>>(tt - tp_).count();
	}
	double GetDurationMs()
	{
		auto tt = std::chrono::high_resolution_clock::now();
		return std::chrono::duration_cast<std::chrono::duration<double, std::milli>>(tt - tp_).count();
	}
	double GetDurationUs()
	{
		auto tt = std::chrono::high_resolution_clock::now();
		return std::chrono::duration_cast<std::chrono::duration<double, std::micro>>(tt - tp_).count();
	}
	uint64_t GetDurationNs()
	{
		auto tt = std::chrono::high_resolution_clock::now();
		return std::chrono::duration_cast<std::chrono::duration<uint64_t, std::nano>>(tt - tp_).count();
	}

private:
	std::chrono::high_resolution_clock::time_point tp_;
};


#endif // CPU_UTILIZATION_H
#include <algorithm>
#include <cmath>
#include <mutex>
#include <string>
#include <utility>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <fstream>
#include <sstream>
#endif

#include "LOICollectionA/include/server/Plugins/web/WebStatus.h"

namespace LOICollection::server::Plugins {
    namespace WebStatusDetail {
        struct CpuSnapshot {
            unsigned long long idle = 0;
            unsigned long long total = 0;
            bool valid = false;
        };

        std::mutex gCpuMutex;
        CpuSnapshot gLastCpu;

        bool readCpu(CpuSnapshot& out) {
#ifdef _WIN32
            FILETIME idleTime{};
            FILETIME kernelTime{};
            FILETIME userTime{};
            if (!GetSystemTimes(&idleTime, &kernelTime, &userTime))
                return false;

            auto toU64 = [](const FILETIME& value) -> unsigned long long {
                ULARGE_INTEGER integer;
                integer.LowPart = value.dwLowDateTime;
                integer.HighPart = value.dwHighDateTime;
                return integer.QuadPart;
            };

            out.idle = toU64(idleTime);
            out.total = toU64(kernelTime) + toU64(userTime);
            return true;
#else
            std::ifstream file("/proc/stat");
            std::string line;
            if (!std::getline(file, line))
                return false;

            std::istringstream stream(line);
            std::string label;
            stream >> label;
            if (label != "cpu")
                return false;

            unsigned long long values[8] = {};
            int count = 0;
            while (count < 8 && (stream >> values[count]))
                ++count;
            if (count < 4)
                return false;

            out.idle = values[3] + (count > 4 ? values[4] : 0);
            out.total = 0;
            for (int i = 0; i < count; ++i)
                out.total += values[i];
            return true;
#endif
        }

        double sampleCpuPercent() {
            CpuSnapshot current;
            if (!readCpu(current))
                return 0.0;

            std::lock_guard lock(gCpuMutex);
            if (!gLastCpu.valid) {
                gLastCpu = current;
                gLastCpu.valid = true;
                return 0.0;
            }

            auto idleDelta = current.idle >= gLastCpu.idle ? current.idle - gLastCpu.idle : 0;
            auto totalDelta = current.total >= gLastCpu.total ? current.total - gLastCpu.total : 0;
            gLastCpu = current;
            gLastCpu.valid = true;

            if (totalDelta == 0)
                return 0.0;

            auto busyDelta = totalDelta - std::min(idleDelta, totalDelta);
            double percent = static_cast<double>(busyDelta) * 100.0 / static_cast<double>(totalDelta);
            return std::clamp(percent, 0.0, 100.0);
        }

        void readMemory(double& usedMb, double& totalMb) {
            usedMb = 0.0;
            totalMb = 0.0;

#ifdef _WIN32
            MEMORYSTATUSEX status{};
            status.dwLength = sizeof(status);
            if (!GlobalMemoryStatusEx(&status))
                return;

            totalMb = static_cast<double>(status.ullTotalPhys) / 1048576.0;
            double availableMb = static_cast<double>(status.ullAvailPhys) / 1048576.0;
            usedMb = std::max(0.0, totalMb - availableMb);
#else
            std::ifstream file("/proc/meminfo");
            if (!file)
                return;

            double totalKb = 0.0;
            double availableKb = 0.0;
            double freeKb = 0.0;
            double buffersKb = 0.0;
            double cachedKb = 0.0;

            std::string line;
            while (std::getline(file, line)) {
                std::istringstream stream(line);
                std::string key;
                double value = 0.0;
                if (!(stream >> key >> value))
                    continue;

                if (key == "MemTotal:")
                    totalKb = value;
                else if (key == "MemAvailable:")
                    availableKb = value;
                else if (key == "MemFree:")
                    freeKb = value;
                else if (key == "Buffers:")
                    buffersKb = value;
                else if (key == "Cached:")
                    cachedKb = value;
            }

            if (availableKb <= 0.0)
                availableKb = freeKb + buffersKb + cachedKb;

            totalMb = totalKb / 1024.0;
            usedMb = std::max(0.0, totalKb - availableKb) / 1024.0;
#endif
        }
    }

    WebServerStatus collectWebServerStatus(
        long long nodeId,
        int onlinePlayers,
        long long uptimeSeconds,
        bool syncEnabled
    ) {
        WebServerStatus status;
        status.nodeId = nodeId;
        status.onlinePlayers = onlinePlayers;
        status.uptimeSeconds = uptimeSeconds > 0 ? uptimeSeconds : 0;
        status.syncEnabled = syncEnabled;
        status.cpuPercent = WebStatusDetail::sampleCpuPercent();
        WebStatusDetail::readMemory(status.memoryUsedMb, status.memoryTotalMb);
        status.memoryPercent = status.memoryTotalMb > 0.0
            ? std::clamp(status.memoryUsedMb * 100.0 / status.memoryTotalMb, 0.0, 100.0)
            : 0.0;
        return status;
    }
}

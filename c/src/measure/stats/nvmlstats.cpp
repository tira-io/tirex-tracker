#include "nvmlstats.hpp"

#include "../../abort.hpp"
#include "../../logging.hpp"
#if defined(_WINDOWS) || defined(_WIN32) || defined(WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif
#include "../utils/osutils.hpp"
#include "../utils/sharedlib.hpp"

#include <nvml/nvml.h>

#include <algorithm>
#include <chrono>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if defined(__linux__) || defined(__APPLE__)
#include <unistd.h>
#elif defined(_WINDOWS) || defined(_WIN32) || defined(WIN32)
#include <windows.h>
#endif

using namespace std::literals;

using tirex::NVMLStats;
using tirex::Stats;

const char* NVMLStats::version = "nvml v." NVML_API_VERSION_STR;
const std::set<tirexMeasure> NVMLStats::measures{TIREX_GPU_SUPPORTED,			TIREX_GPU_MODEL_NAME,
												 TIREX_GPU_NUM_CORES,			TIREX_GPU_USED_PROCESS_PERCENT,
												 TIREX_GPU_USED_SYSTEM_PERCENT, TIREX_GPU_VRAM_USED_PROCESS_MB,
												 TIREX_GPU_VRAM_USED_SYSTEM_MB, TIREX_GPU_VRAM_AVAILABLE_SYSTEM_MB};

struct NVMLLib final : tirex::utils::SharedLib {
public:
	using INIT_V2 = nvmlReturn_t (*)(void);
	INIT_V2 init = load<INIT_V2>({"nvmlInit_v2"});

	using ERROR_STRING = const char* (*)(nvmlReturn_t result);
	ERROR_STRING errorString = load<ERROR_STRING>({"nvmlErrorString"});

	/** SYSTEM */
	using SYSTEM_GET_DRIVER_VERSION = nvmlReturn_t (*)(char* version, unsigned int length);
	SYSTEM_GET_DRIVER_VERSION systemGetDriverVersion = load<SYSTEM_GET_DRIVER_VERSION>({"nvmlSystemGetDriverVersion"});

	/** DEVICE **/
	using DEVICE_GET_COUNT = nvmlReturn_t (*)(unsigned int* deviceCount);
	DEVICE_GET_COUNT deviceGetCount = load<DEVICE_GET_COUNT>({"nvmlDeviceGetCount_v2"});
	using DEVICE_GET_HANDLE_BY_INDEX = nvmlReturn_t (*)(unsigned int index, nvmlDevice_t* device);
	DEVICE_GET_HANDLE_BY_INDEX deviceGetHandleByIndex =
			load<DEVICE_GET_HANDLE_BY_INDEX>({"nvmlDeviceGetHandleByIndex_v2"});
	using DEVICE_GET_ARCHITECTURE = nvmlReturn_t (*)(nvmlDevice_t device, nvmlDeviceArchitecture_t* arch);
	DEVICE_GET_ARCHITECTURE deviceGetArchitecture = load<DEVICE_GET_ARCHITECTURE>({"nvmlDeviceGetArchitecture"});
	using DEVICE_GET_NAME = nvmlReturn_t (*)(nvmlDevice_t device, char* name, unsigned int length);
	DEVICE_GET_NAME deviceGetName = load<DEVICE_GET_NAME>({"nvmlDeviceGetName"});
	using DEVICE_GET_NUM_GPU_CORES = nvmlReturn_t (*)(nvmlDevice_t device, unsigned int* numCores);
	DEVICE_GET_NUM_GPU_CORES deviceGetNumGpuCores = load<DEVICE_GET_NUM_GPU_CORES>({"nvmlDeviceGetNumGpuCores"});
	using NVML_DEVICE_GET_UTILIZATION_RATES = nvmlReturn_t (*)(nvmlDevice_t device, nvmlUtilization_t* utilization);
	NVML_DEVICE_GET_UTILIZATION_RATES deviceGetUtilizationRates =
			load<NVML_DEVICE_GET_UTILIZATION_RATES>({"nvmlDeviceGetUtilizationRates"});
	using DEVICE_GET_MEMORY_INFO = nvmlReturn_t (*)(nvmlDevice_t device, nvmlMemory_t* memory);
	DEVICE_GET_MEMORY_INFO deviceGetMemoryInfo = load<DEVICE_GET_MEMORY_INFO>({"nvmlDeviceGetMemoryInfo"});

	using DEVICE_GET_COMPUTE_RUNNING_PROCESSES = nvmlReturn_t (*)(nvmlDevice_t device, unsigned int* infoCount, nvmlProcessInfo_t* infos);
	DEVICE_GET_COMPUTE_RUNNING_PROCESSES deviceGetComputeRunningProcesses =
			load<DEVICE_GET_COMPUTE_RUNNING_PROCESSES>({"nvmlDeviceGetComputeRunningProcesses_v3"});

	using DEVICE_GET_PROCESS_UTILIZATION = nvmlReturn_t (*)(
			nvmlDevice_t device, nvmlProcessUtilizationSample_t* utilization, unsigned int* processSamplesCount,
			unsigned long long lastSeenTimeStamp
	);
	DEVICE_GET_PROCESS_UTILIZATION deviceGetProcessUtilization =
			load<DEVICE_GET_PROCESS_UTILIZATION>({"nvmlDeviceGetProcessUtilization"});

#if defined(__linux__)
	NVMLLib() : tirex::utils::SharedLib("libnvidia-ml.so.1") {}
#elif defined(__APPLE__)
	/* "MacOS is not supported to fetch NVIDIA GPU information */
	NVMLLib() : tirex::utils::SharedLib() {}
#elif defined(_WINDOWS) || defined(_WIN32) || defined(WIN32)
	NVMLLib() : tirex::utils::SharedLib("nvml.dll") {}
#else
#error "Unsupported OS"
#endif
} nvml;

static const char* nvmlArchToStr(nvmlDeviceArchitecture_t arch) {
	switch (arch) {
	case NVML_DEVICE_ARCH_KEPLER:
		return "Kepler";
	case NVML_DEVICE_ARCH_MAXWELL:
		return "Maxwell";
	case NVML_DEVICE_ARCH_PASCAL:
		return "Pascal";
	case NVML_DEVICE_ARCH_VOLTA:
		return "Volta";
	case NVML_DEVICE_ARCH_TURING:
		return "Turing";
	case NVML_DEVICE_ARCH_AMPERE:
		return "Ampere";
	case NVML_DEVICE_ARCH_ADA:
		return "Ada";
	case NVML_DEVICE_ARCH_HOPPER:
		return "Hopper";
	}
	return "Unknown";
}

static bool initNVML() {
	if (!nvml.good())
		return false;
	switch (nvml.init()) {
	case NVML_SUCCESS:
		char buf[80];
		nvml.systemGetDriverVersion(buf, sizeof(buf) - 1);
		tirex::log::info("gpustats", "NVML was loaded successfully with driver version {}", buf);
		return true;
	case NVML_ERROR_DRIVER_NOT_LOADED:
		tirex::log::warn("gpustats", "No NVIDIA driver is running");
		break;
	case NVML_ERROR_NO_PERMISSION:
		tirex::log::error("gpustats", "I don't have permission to talk to the driver");
		break;
	default:
		break;
	}
	return false;
}

NVMLStats::NVMLStats(const TrackingTarget& target) : nvml({.supported = initNVML(), .devices = {}}), target(target) {
	if (!nvml.supported)
		return;
	unsigned int count;
	switch (nvmlReturn_t err; err = ::nvml.deviceGetCount(&count)) {
	case NVML_SUCCESS:
		tirex::log::info("gpustats", "Found {} device(s):", count);
		for (unsigned i = 0u; i < count; ++i) {
			nvmlDevice_t device;
			switch (nvmlReturn_t ret; ret = ::nvml.deviceGetHandleByIndex(i, &device)) {
			case NVML_SUCCESS:
				nvmlDeviceArchitecture_t arch;
				::nvml.deviceGetArchitecture(device, &arch);
				char name[96];
				::nvml.deviceGetName(device, name, sizeof(name) - 1);
				tirex::log::info("gpustats", "\t[{}] {} ({} Architecture)", i, name, nvmlArchToStr(arch));
				nvml.devices.emplace_back(device);
				break;
			default:
				tirex::log::error(
						"gpustats", "\t[{}] fetching handle failed with error {}", i, ::nvml.errorString(ret)
				);
				break;
			}
		}
		break;
	default:
		tirex::log::error("gpustats", "Fetching devices failed with error {}", ::nvml.errorString(err));
		break;
	}
}

void NVMLStats::start() {
	const auto cutoff = std::chrono::duration_cast<std::chrono::microseconds>(
			std::chrono::system_clock::now().time_since_epoch()
	).count();
	for (auto device : nvml.devices)
		nvml.lastSeenProcessSampleTimestamps[device] = static_cast<unsigned long long>(cutoff);
}

void NVMLStats::step() {
	if (!nvml.supported)
		return;
	nvmlMemory_t memory;
	/** \todo support multi-gpu **/
	for (auto device : nvml.devices) {
		if (nvmlReturn_t ret; (ret = ::nvml.deviceGetMemoryInfo(device, &memory)) == NVML_SUCCESS) {
			nvml.vramUsageTotal.addValue(memory.used / 1000 / 1000);
		} else {
			static bool logged = false;
			if (!logged) { // Make sure that we log this message only once
				tirex::log::error("gpustats", "Could not fetch memory information: {}", ::nvml.errorString(ret));
				logged = true;
			}
			tirex::abort(tirexLogLevel::ERROR, "Could not fetch GPU memory information"); /** \todo how to handle? **/
		}
		nvmlUtilization_t util;
		if (nvmlReturn_t ret; (ret = ::nvml.deviceGetUtilizationRates(device, &util)) == NVML_SUCCESS) {
			nvml.utilizationTotal.addValue(util.gpu);
		} else {
			static bool logged = false;
			if (!logged) { // Make sure that we log this message only once
				tirex::log::critical(
						"gpustats", "Could not fetch utilization information: {}", ::nvml.errorString(ret)
				);
				logged = true;
			}
			tirex::abort(
					tirexLogLevel::ERROR, "Could not fetch GPU utlization information"
			); /** \todo how to handle? **/
		}
	}

	stepProcess();
}

std::vector<int64_t> NVMLStats::trackedPids() const {
	if (target.trackSubprocesses)
		return tirex::utils::discoverProcessTree(target.pid);
	if (target.pid != TIREX_PID_SELF)
		return {target.pid};
#if defined(_WINDOWS) || defined(_WIN32) || defined(WIN32)
	return {static_cast<int64_t>(GetCurrentProcessId())};
#else
	return {static_cast<int64_t>(getpid())};
#endif
}

/** @brief Logs an error only the first time it is encountered (step() runs in a tight loop). */
static void logProcessQueryErrorOnce(const char* what, nvmlReturn_t ret) {
	static thread_local std::unordered_set<std::string> logged;
	if (logged.insert(what).second)
		tirex::log::warn("gpustats", "Could not fetch {}: {}", what, ::nvml.errorString(ret));
}

/**
 * @brief Collects VRAM and utilization of the tracked processes.
 * @details NVML reports PIDs as seen from the host's PID namespace. Inside a container with its own PID namespace the
 * tracked PIDs therefore don't match and the process measures stay at 0 (the system-wide measures remain valid).
 * Only compute processes are considered for VRAM.
 */
void NVMLStats::stepProcess() {
	if ((!enabled.contains(TIREX_GPU_USED_PROCESS_PERCENT) && !enabled.contains(TIREX_GPU_VRAM_USED_PROCESS_MB)) ||
		(!::nvml.deviceGetComputeRunningProcesses && !::nvml.deviceGetProcessUtilization))
		return;
	const auto pids = trackedPids();
	const std::unordered_set<unsigned> tracked(pids.begin(), pids.end());

	unsigned long long vramBytes = 0;
	unsigned utilization = 0;
	bool vramQueried = ::nvml.deviceGetComputeRunningProcesses && !nvml.devices.empty();
	bool utilQueried = ::nvml.deviceGetProcessUtilization && !nvml.devices.empty();

	for (auto device : nvml.devices) {
		if (::nvml.deviceGetComputeRunningProcesses) {
			std::vector<nvmlProcessInfo_t> infos(8);
			nvmlReturn_t ret;
			unsigned int count;
			do { // The list may grow between the size query and the fetch, so retry
				count = static_cast<unsigned int>(infos.size());
				ret = ::nvml.deviceGetComputeRunningProcesses(device, &count, infos.data());
				if (ret == NVML_ERROR_INSUFFICIENT_SIZE)
					infos.resize(std::max<size_t>(count, infos.size()) + 4);
			} while (ret == NVML_ERROR_INSUFFICIENT_SIZE);
			if (ret == NVML_SUCCESS) {
				for (unsigned int i = 0; i < count; ++i)
					if (tracked.contains(infos[i].pid) && infos[i].usedGpuMemory != static_cast<unsigned long long>(NVML_VALUE_NOT_AVAILABLE))
						vramBytes += infos[i].usedGpuMemory;
			} else {
				vramQueried = false;
				logProcessQueryErrorOnce("per-process GPU memory", ret);
			}
		}

		if (::nvml.deviceGetProcessUtilization) {
			auto& lastSeen = nvml.lastSeenProcessSampleTimestamps[device];
			unsigned int count = 0;
			nvmlReturn_t ret = ::nvml.deviceGetProcessUtilization(device, nullptr, &count, lastSeen);
			if (ret == NVML_ERROR_NOT_FOUND) { // No samples since the last call: the GPU was idle
				continue;
			}
			if (ret != NVML_ERROR_INSUFFICIENT_SIZE && ret != NVML_SUCCESS) {
				utilQueried = false;
				logProcessQueryErrorOnce("per-process GPU utilization", ret);
				continue;
			}
			std::vector<nvmlProcessUtilizationSample_t> samples(count + 4);
			do {
				count = static_cast<unsigned int>(samples.size());
				ret = ::nvml.deviceGetProcessUtilization(device, samples.data(), &count, lastSeen);
				if (ret == NVML_ERROR_INSUFFICIENT_SIZE)
					samples.resize(std::max<size_t>(count, samples.size()) + 4);
			} while (ret == NVML_ERROR_INSUFFICIENT_SIZE);
			if (ret == NVML_ERROR_NOT_FOUND) {
				continue;
			}
			if (ret != NVML_SUCCESS) {
				utilQueried = false;
				logProcessQueryErrorOnce("per-process GPU utilization", ret);
				continue;
			}
			// Several samples may exist per process; use the newest one of each tracked process
			std::unordered_map<unsigned, nvmlProcessUtilizationSample_t> latest;
			for (unsigned int i = 0; i < count; ++i) {
				lastSeen = std::max(lastSeen, samples[i].timeStamp);
				if (!tracked.contains(samples[i].pid))
					continue;
				if (auto it = latest.find(samples[i].pid); it == latest.end() || it->second.timeStamp < samples[i].timeStamp)
					latest[samples[i].pid] = samples[i];
			}
			unsigned deviceUtil = 0;
			for (const auto& [_, sample] : latest)
				deviceUtil += sample.smUtil;
			utilization = std::max(utilization, std::min(deviceUtil, 100u));
		}
	}
	if (vramQueried)
		nvml.vramUsageProcess.addValue(static_cast<unsigned>(vramBytes / 1000 / 1000));
	if (utilQueried)
		nvml.utilizationProcess.addValue(utilization);
}

std::set<tirexMeasure> NVMLStats::providedMeasures() noexcept {
	if (nvml.supported)
		return measures;
	return {};
}

Stats NVMLStats::getStats() {
	if (nvml.supported) {
		return makeFilteredStats(
				enabled, std::pair{TIREX_GPU_USED_PROCESS_PERCENT, std::cref(nvml.utilizationProcess)},
				std::pair{TIREX_GPU_USED_SYSTEM_PERCENT, std::cref(nvml.utilizationTotal)},
				std::pair{TIREX_GPU_VRAM_USED_PROCESS_MB, std::cref(nvml.vramUsageProcess)},
				std::pair{TIREX_GPU_VRAM_USED_SYSTEM_MB, std::cref(nvml.vramUsageTotal)}
		);
	} else {
		return {};
	}
}
Stats NVMLStats::getInfo() {
	if (nvml.supported) {
		std::string modelName;
		std::string vramTotal;
		std::string cores;
		for (auto& device : nvml.devices) {
			// Device Info
			char name[96];
			unsigned int ncores;
			if (nvmlReturn_t ret; (ret = ::nvml.deviceGetName(device, name, sizeof(name) - 1)) == NVML_SUCCESS) {
				modelName += std::string(name) + ",";
			} else {
				modelName += "<error>,";
			}
			if (nvmlReturn_t ret; (ret = ::nvml.deviceGetNumGpuCores(device, &ncores)) == NVML_SUCCESS) {
				cores += std::to_string(ncores) + ",";
			} else {
				cores += "<error>,";
			}
			// Memory Info
			nvmlMemory_t memory;
			if (nvmlReturn_t ret; (ret = ::nvml.deviceGetMemoryInfo(device, &memory)) == NVML_SUCCESS) {
				vramTotal += std::to_string(memory.total / 1000 / 1000) + ",";
			} else {
				vramTotal += "<error>,";
			}
		}

		return makeFilteredStats(
				enabled, std::pair{TIREX_GPU_SUPPORTED, "1"s}, std::pair{TIREX_GPU_MODEL_NAME, modelName},
				std::pair{TIREX_GPU_NUM_CORES, cores}, std::pair{TIREX_GPU_VRAM_AVAILABLE_SYSTEM_MB, vramTotal}
		);
	} else {
		return makeFilteredStats(enabled, std::pair{TIREX_GPU_SUPPORTED, "0"s});
	}
}
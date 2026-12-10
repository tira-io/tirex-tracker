// A fake libnvidia-ml.so.1 that lets tests script what NVML reports, so that NVMLStats can be tested without a GPU.
#include <nvml/nvml.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

#define FAKE_EXPORT extern "C" __attribute__((visibility("default")))

namespace {
	struct Device {
		std::vector<nvmlProcessInfo_t> processes;
		std::vector<nvmlProcessUtilizationSample_t> samples;
		nvmlReturn_t processesError = NVML_SUCCESS;
		nvmlReturn_t samplesError = NVML_SUCCESS;
		unsigned processCalls = 0;
		unsigned sampleCalls = 0;
		unsigned sampleGrowths = 0;
	};
	struct {
		std::array<Device, 2> devices;
		unsigned count = 1;
	} state;
	Device& getDevice(nvmlDevice_t device) {
		return state.devices[reinterpret_cast<uintptr_t>(device) - 1];
	}
} // namespace

FAKE_EXPORT void fake_nvml_reset() { state = {}; }
FAKE_EXPORT void fake_nvml_set_device_count(unsigned count) { state.count = count; }
FAKE_EXPORT void fake_nvml_add_process_on_device(unsigned device, unsigned pid, unsigned long long bytes) {
	nvmlProcessInfo_t info{};
	info.pid = pid;
	info.usedGpuMemory = bytes;
	state.devices[device].processes.push_back(info);
}
FAKE_EXPORT void fake_nvml_add_process(unsigned pid, unsigned long long bytes) {
	fake_nvml_add_process_on_device(0, pid, bytes);
}
FAKE_EXPORT void fake_nvml_add_sample_on_device(unsigned device, unsigned pid, unsigned long long timestamp, unsigned smUtil) {
	nvmlProcessUtilizationSample_t sample{};
	sample.pid = pid;
	sample.timeStamp = timestamp;
	sample.smUtil = smUtil;
	state.devices[device].samples.push_back(sample);
}
FAKE_EXPORT void fake_nvml_add_sample(unsigned pid, unsigned long long timestamp, unsigned smUtil) {
	fake_nvml_add_sample_on_device(0, pid, timestamp, smUtil);
}
FAKE_EXPORT void fake_nvml_clear_samples() { state.devices[0].samples.clear(); }
FAKE_EXPORT void fake_nvml_set_process_error_on_device(unsigned device, int err) {
	state.devices[device].processesError = static_cast<nvmlReturn_t>(err);
}
FAKE_EXPORT void fake_nvml_set_sample_error_on_device(unsigned device, int err) {
	state.devices[device].samplesError = static_cast<nvmlReturn_t>(err);
}
FAKE_EXPORT void fake_nvml_set_process_error(int err) { fake_nvml_set_process_error_on_device(0, err); }
FAKE_EXPORT void fake_nvml_set_sample_error(int err) { fake_nvml_set_sample_error_on_device(0, err); }
FAKE_EXPORT unsigned fake_nvml_process_calls() { return state.devices[0].processCalls; }
FAKE_EXPORT unsigned fake_nvml_sample_calls() { return state.devices[0].sampleCalls; }
FAKE_EXPORT void fake_nvml_grow_samples_on_fetch(unsigned times) { state.devices[0].sampleGrowths = times; }

FAKE_EXPORT nvmlReturn_t nvmlInit_v2() { return NVML_SUCCESS; }
FAKE_EXPORT const char* nvmlErrorString(nvmlReturn_t) { return "fake error"; }
FAKE_EXPORT nvmlReturn_t nvmlSystemGetDriverVersion(char* version, unsigned int length) {
	std::strncpy(version, "0.0.fake", length);
	return NVML_SUCCESS;
}
FAKE_EXPORT nvmlReturn_t nvmlDeviceGetCount_v2(unsigned int* count) {
	*count = state.count;
	return NVML_SUCCESS;
}
FAKE_EXPORT nvmlReturn_t nvmlDeviceGetHandleByIndex_v2(unsigned int index, nvmlDevice_t* device) {
	*device = reinterpret_cast<nvmlDevice_t>(static_cast<uintptr_t>(index) + 1);
	return NVML_SUCCESS;
}
FAKE_EXPORT nvmlReturn_t nvmlDeviceGetArchitecture(nvmlDevice_t, nvmlDeviceArchitecture_t* arch) {
	*arch = NVML_DEVICE_ARCH_TURING;
	return NVML_SUCCESS;
}
FAKE_EXPORT nvmlReturn_t nvmlDeviceGetName(nvmlDevice_t, char* name, unsigned int length) {
	std::strncpy(name, "Fake GPU", length);
	return NVML_SUCCESS;
}
FAKE_EXPORT nvmlReturn_t nvmlDeviceGetNumGpuCores(nvmlDevice_t, unsigned int* cores) {
	*cores = 1;
	return NVML_SUCCESS;
}
FAKE_EXPORT nvmlReturn_t nvmlDeviceGetUtilizationRates(nvmlDevice_t, nvmlUtilization_t* util) {
	util->gpu = 0;
	util->memory = 0;
	return NVML_SUCCESS;
}
FAKE_EXPORT nvmlReturn_t nvmlDeviceGetMemoryInfo(nvmlDevice_t, nvmlMemory_t* memory) {
	memory->total = 2'000'000'000;
	memory->used = 0;
	memory->free = memory->total;
	return NVML_SUCCESS;
}

FAKE_EXPORT nvmlReturn_t
nvmlDeviceGetComputeRunningProcesses_v3(nvmlDevice_t device, unsigned int* count, nvmlProcessInfo_t* infos) {
	auto& state = getDevice(device);
	++state.processCalls;
	if (state.processesError != NVML_SUCCESS)
		return state.processesError;
	const auto available = static_cast<unsigned int>(state.processes.size());
	const bool fits = *count >= available;
	const unsigned int capacity = *count;
	*count = available;
	if (!fits)
		return NVML_ERROR_INSUFFICIENT_SIZE;
	std::copy_n(state.processes.begin(), std::min(available, capacity), infos);
	return NVML_SUCCESS;
}

// Mirrors NVML: only samples newer than lastSeenTimeStamp are reported; a null buffer queries the required size.
FAKE_EXPORT nvmlReturn_t nvmlDeviceGetProcessUtilization(
		nvmlDevice_t device, nvmlProcessUtilizationSample_t* samples, unsigned int* count, unsigned long long lastSeen
) {
	auto& state = getDevice(device);
	++state.sampleCalls;
	if (state.samplesError != NVML_SUCCESS)
		return state.samplesError;
	if (samples && state.sampleGrowths && !state.samples.empty()) {
		--state.sampleGrowths;
		auto sample = state.samples.back();
		for (unsigned i = 0; i < 6; ++i) {
			++sample.timeStamp;
			sample.smUtil = 75;
			state.samples.push_back(sample);
		}
	}
	std::vector<nvmlProcessUtilizationSample_t> fresh;
	std::copy_if(state.samples.begin(), state.samples.end(), std::back_inserter(fresh), [&](const auto& s) {
		return s.timeStamp > lastSeen;
	});
	if (fresh.empty())
		return NVML_ERROR_NOT_FOUND;
	if (samples == nullptr || *count < fresh.size()) {
		*count = static_cast<unsigned int>(fresh.size());
		return NVML_ERROR_INSUFFICIENT_SIZE;
	}
	*count = static_cast<unsigned int>(fresh.size());
	std::copy(fresh.begin(), fresh.end(), samples);
	return NVML_SUCCESS;
}

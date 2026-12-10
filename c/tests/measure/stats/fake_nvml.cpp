// A fake libnvidia-ml.so.1 that lets tests script what NVML reports, so that NVMLStats can be tested without a GPU.
#include <nvml/nvml.h>

#include <algorithm>
#include <cstring>
#include <vector>

#define FAKE_EXPORT extern "C" __attribute__((visibility("default")))

namespace {
	struct {
		std::vector<nvmlProcessInfo_t> processes;
		std::vector<nvmlProcessUtilizationSample_t> samples;
		nvmlReturn_t processesError = NVML_SUCCESS;
		nvmlReturn_t samplesError = NVML_SUCCESS;
	} state;
} // namespace

FAKE_EXPORT void fake_nvml_reset() { state = {}; }
FAKE_EXPORT void fake_nvml_add_process(unsigned pid, unsigned long long bytes) {
	nvmlProcessInfo_t info{};
	info.pid = pid;
	info.usedGpuMemory = bytes;
	state.processes.push_back(info);
}
FAKE_EXPORT void fake_nvml_add_sample(unsigned pid, unsigned long long timestamp, unsigned smUtil) {
	nvmlProcessUtilizationSample_t sample{};
	sample.pid = pid;
	sample.timeStamp = timestamp;
	sample.smUtil = smUtil;
	state.samples.push_back(sample);
}
FAKE_EXPORT void fake_nvml_clear_samples() { state.samples.clear(); }
FAKE_EXPORT void fake_nvml_set_process_error(int err) { state.processesError = static_cast<nvmlReturn_t>(err); }
FAKE_EXPORT void fake_nvml_set_sample_error(int err) { state.samplesError = static_cast<nvmlReturn_t>(err); }

FAKE_EXPORT nvmlReturn_t nvmlInit_v2() { return NVML_SUCCESS; }
FAKE_EXPORT const char* nvmlErrorString(nvmlReturn_t) { return "fake error"; }
FAKE_EXPORT nvmlReturn_t nvmlSystemGetDriverVersion(char* version, unsigned int length) {
	std::strncpy(version, "0.0.fake", length);
	return NVML_SUCCESS;
}
FAKE_EXPORT nvmlReturn_t nvmlDeviceGetCount_v2(unsigned int* count) {
	*count = 1;
	return NVML_SUCCESS;
}
FAKE_EXPORT nvmlReturn_t nvmlDeviceGetHandleByIndex_v2(unsigned int, nvmlDevice_t* device) {
	*device = reinterpret_cast<nvmlDevice_t>(0x1);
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
nvmlDeviceGetComputeRunningProcesses_v3(nvmlDevice_t, unsigned int* count, nvmlProcessInfo_t* infos) {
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
		nvmlDevice_t, nvmlProcessUtilizationSample_t* samples, unsigned int* count, unsigned long long lastSeen
) {
	if (state.samplesError != NVML_SUCCESS)
		return state.samplesError;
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

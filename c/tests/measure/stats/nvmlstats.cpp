// Tests NVMLStats against a fake libnvidia-ml.so.1 (see fake_nvml.cpp) so that no GPU is needed.
#include <measure/stats/nvmlstats.hpp>

#include <nvml/nvml.h>

#include <catch2/catch_test_macros.hpp>

#include <dlfcn.h>
#include <unistd.h>

#include <chrono>
#include <memory>
#include <vector>

namespace {
	constexpr unsigned long long MB = 1000 * 1000;
	constexpr int64_t trackedPid = 4242;
	constexpr unsigned otherPid = 777;

	unsigned long long futureTimestamp() {
		return std::chrono::duration_cast<std::chrono::microseconds>(
				std::chrono::system_clock::now().time_since_epoch()
		).count() + 1'000'000;
	}

	class Fake {
	public:
		Fake() : lib(dlopen("libnvidia-ml.so.1", RTLD_NOW | RTLD_NOLOAD), dlclose) {
			REQUIRE(lib != nullptr);
			fn<void (*)()>("fake_nvml_reset")();
		}
		void addProcess(unsigned pid, unsigned long long bytes) {
			fn<void (*)(unsigned, unsigned long long)>("fake_nvml_add_process")(pid, bytes);
		}
		void addSample(unsigned pid, unsigned long long timestamp, unsigned smUtil) {
			fn<void (*)(unsigned, unsigned long long, unsigned)>("fake_nvml_add_sample")(pid, timestamp, smUtil);
		}
		void setProcessError(int err) { fn<void (*)(int)>("fake_nvml_set_process_error")(err); }
		void setSampleError(int err) { fn<void (*)(int)>("fake_nvml_set_sample_error")(err); }
		void setDeviceCount(unsigned count) { fn<void (*)(unsigned)>("fake_nvml_set_device_count")(count); }
		void addDeviceSample(unsigned device, unsigned pid, unsigned long long timestamp, unsigned util) {
			fn<void (*)(unsigned, unsigned, unsigned long long, unsigned)>("fake_nvml_add_sample_on_device")(
					device, pid, timestamp, util
			);
		}
		void setDeviceProcessError(unsigned device, int err) {
			fn<void (*)(unsigned, int)>("fake_nvml_set_process_error_on_device")(device, err);
		}
		void setDeviceSampleError(unsigned device, int err) {
			fn<void (*)(unsigned, int)>("fake_nvml_set_sample_error_on_device")(device, err);
		}
		void growSamplesOnFetch(unsigned times) { fn<void (*)(unsigned)>("fake_nvml_grow_samples_on_fetch")(times); }
		unsigned processCalls() { return fn<unsigned (*)()>("fake_nvml_process_calls")(); }
		unsigned sampleCalls() { return fn<unsigned (*)()>("fake_nvml_sample_calls")(); }

	private:
		std::unique_ptr<void, int (*)(void*)> lib;
		template <typename T>
		T fn(const char* name) {
			auto* sym = reinterpret_cast<T>(dlsym(lib.get(), name));
			REQUIRE(sym != nullptr);
			return sym;
		}
	};

	struct Measured {
		tirex::TrackingTarget target;
		tirex::NVMLStats stats;
		explicit Measured(int64_t pid = trackedPid) : target(pid), stats(target) {
			stats.requestMeasures({TIREX_GPU_USED_PROCESS_PERCENT, TIREX_GPU_VRAM_USED_PROCESS_MB});
			stats.start();
		}
		const tirex::TimeSeries<unsigned>& series(tirexMeasure measure) {
			tirex::Stats current = stats.getStats();
			return std::get<std::reference_wrapper<const tirex::TimeSeries<unsigned>>>(current.at(measure));
		}
		const tirex::TimeSeries<unsigned>& vram() { return series(TIREX_GPU_VRAM_USED_PROCESS_MB); }
		const tirex::TimeSeries<unsigned>& util() { return series(TIREX_GPU_USED_PROCESS_PERCENT); }
	};
} // namespace

TEST_CASE("NVMLStats process VRAM only counts tracked pids", "[NVMLStats]") {
	Fake fake;
	fake.addProcess(trackedPid, 300 * MB);
	fake.addProcess(otherPid, 900 * MB);
	fake.addProcess(trackedPid, ~0ULL); // NVML_VALUE_NOT_AVAILABLE must not be summed

	Measured m;
	m.stats.step();
	CHECK(m.vram().size() == 1);
	CHECK(m.vram().maxValue() == 300);
}

TEST_CASE("NVMLStats resolves TIREX_PID_SELF to the calling process", "[NVMLStats]") {
	Fake fake;
	fake.addProcess(static_cast<unsigned>(getpid()), 50 * MB);
	fake.addProcess(otherPid, 900 * MB);

	Measured m{TIREX_PID_SELF};
	m.stats.step();
	CHECK(m.vram().maxValue() == 50);
}

TEST_CASE("NVMLStats retries when more processes run than the initial buffer holds", "[NVMLStats]") {
	Fake fake;
	for (unsigned pid = 1000; pid < 1040; ++pid)
		fake.addProcess(pid, 1 * MB);
	fake.addProcess(trackedPid, 10 * MB);

	Measured m;
	m.stats.step();
	CHECK(m.vram().maxValue() == 10);
}

TEST_CASE("NVMLStats process utilization uses newest sample per pid, capped at 100", "[NVMLStats]") {
	Fake fake;
	Measured m;
	auto time = futureTimestamp();
	fake.addSample(trackedPid, time, 20);
	fake.addSample(trackedPid, time + 10, 60); // newest for the tracked pid wins
	fake.addSample(otherPid, time + 10, 99);	// ignored

	m.stats.step();
	CHECK(m.util().maxValue() == 60);

	// Values above 100% (e.g. summed over subprocesses) are capped
	fake.addSample(trackedPid, time + 20, 250);
	m.stats.step();
	CHECK(m.util().maxValue() == 100);
}

TEST_CASE("NVMLStats does not reuse already seen utilization samples", "[NVMLStats]") {
	Fake fake;
	Measured m;
	fake.addSample(trackedPid, futureTimestamp(), 80);
	m.stats.step();
	m.stats.step(); // no new samples: the GPU was idle for the tracked process
	auto [timepoints, values] = m.util().timeseries();
	(void)timepoints;
	REQUIRE(values.size() == 2);
	CHECK(values[0] == 80);
	CHECK(values[1] == 0);
}

TEST_CASE("NVMLStats retries when utilization samples grow during fetch", "[NVMLStats]") {
	Fake fake;
	Measured m;
	fake.addSample(trackedPid, futureTimestamp(), 20);
	fake.growSamplesOnFetch(2);
	m.stats.step();
	REQUIRE(m.util().size() == 1);
	CHECK(m.util().maxValue() == 75);
	CHECK(fake.sampleCalls() == 4);
	m.stats.step();
	auto [timepoints, values] = m.util().timeseries();
	(void)timepoints;
	REQUIRE(values.size() == 2);
	CHECK(values[1] == 0);
}

TEST_CASE("NVMLStats records nothing when the process queries fail", "[NVMLStats]") {
	Fake fake;
	fake.setProcessError(NVML_ERROR_NOT_SUPPORTED);
	fake.setSampleError(NVML_ERROR_NOT_SUPPORTED);

	Measured m;
	m.stats.step();
	m.stats.step();
	CHECK(m.vram().size() == 0);
	CHECK(m.util().size() == 0);
}

TEST_CASE("NVMLStats ignores utilization history before tracking starts", "[NVMLStats]") {
	Fake fake;
	fake.addSample(trackedPid, 1, 100);
	Measured m;
	m.stats.step();
	CHECK(m.util().maxValue() == 0);
	fake.addSample(trackedPid, futureTimestamp(), 20);
	m.stats.step();
	CHECK(m.util().maxValue() == 20);
}

TEST_CASE("NVMLStats keeps separate utilization cursors per device", "[NVMLStats]") {
	Fake fake;
	fake.setDeviceCount(2);
	Measured m;
	auto time = futureTimestamp();
	fake.addDeviceSample(0, trackedPid, time, 10);
	fake.addDeviceSample(1, trackedPid, time + 20, 30);
	m.stats.step();
	fake.addDeviceSample(0, trackedPid, time + 10, 80);
	m.stats.step();
	auto [timepoints, values] = m.util().timeseries();
	(void)timepoints;
	REQUIRE(values.size() == 2);
	CHECK(values[0] == 40);
	CHECK(values[1] == 80);
}

TEST_CASE("NVMLStats preserves a failed device's utilization cursor", "[NVMLStats]") {
	Fake fake;
	fake.setDeviceCount(2);
	Measured m;
	auto time = futureTimestamp();
	fake.addDeviceSample(0, trackedPid, time + 20, 10);
	fake.addDeviceSample(1, trackedPid, time + 10, 80);
	fake.setDeviceSampleError(1, NVML_ERROR_NOT_SUPPORTED);
	m.stats.step();
	CHECK(m.util().size() == 0);
	fake.setDeviceSampleError(1, NVML_SUCCESS);
	m.stats.step();
	REQUIRE(m.util().size() == 1);
	CHECK(m.util().maxValue() == 80);
}

TEST_CASE("NVMLStats rejects partial multi-device process aggregates", "[NVMLStats]") {
	for (unsigned failedDevice : {0u, 1u}) {
		Fake fake;
		fake.setDeviceCount(2);
		fake.setDeviceProcessError(failedDevice, NVML_ERROR_NOT_SUPPORTED);
		fake.setDeviceSampleError(failedDevice, NVML_ERROR_NOT_SUPPORTED);
		Measured m;
		m.stats.step();
		CHECK(m.vram().size() == 0);
		CHECK(m.util().size() == 0);
		fake.setDeviceProcessError(failedDevice, NVML_SUCCESS);
		fake.setDeviceSampleError(failedDevice, NVML_SUCCESS);
		m.stats.step();
		CHECK(m.vram().size() == 1);
		CHECK(m.util().size() == 1);
	}
}

TEST_CASE("NVMLStats skips process queries for system-only measures", "[NVMLStats]") {
	Fake fake;
	tirex::TrackingTarget target{trackedPid, true};
	tirex::NVMLStats stats{target};
	stats.requestMeasures({TIREX_GPU_USED_SYSTEM_PERCENT});
	stats.start();
	stats.step();
	CHECK(fake.processCalls() == 0);
	CHECK(fake.sampleCalls() == 0);
}

TEST_CASE("NVMLStats sums process utilization over devices", "[NVMLStats]") {
	Fake fake;
	fake.setDeviceCount(2);
	Measured m;
	auto time = futureTimestamp();
	fake.addDeviceSample(0, trackedPid, time, 60);
	fake.addDeviceSample(1, trackedPid, time, 70);
	m.stats.step();
	CHECK(m.util().maxValue() == 130);
}

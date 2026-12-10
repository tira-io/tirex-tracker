// Tests NVMLStats against a fake libnvidia-ml.so.1 (see fake_nvml.cpp) so that no GPU is needed.
#include <measure/stats/nvmlstats.hpp>

#include <nvml/nvml.h>

#include <catch2/catch_test_macros.hpp>

#include <dlfcn.h>
#include <unistd.h>

#include <vector>

namespace {
	constexpr unsigned long long MB = 1000 * 1000;
	constexpr int64_t trackedPid = 4242;
	constexpr unsigned otherPid = 777;

	struct Fake {
		void* lib = dlopen("libnvidia-ml.so.1", RTLD_NOW | RTLD_NOLOAD);
		template <typename T>
		T fn(const char* name) {
			REQUIRE(lib != nullptr);
			auto* sym = reinterpret_cast<T>(dlsym(lib, name));
			REQUIRE(sym != nullptr);
			return sym;
		}
		void reset() { fn<void (*)()>("fake_nvml_reset")(); }
		void addProcess(unsigned pid, unsigned long long bytes) {
			fn<void (*)(unsigned, unsigned long long)>("fake_nvml_add_process")(pid, bytes);
		}
		void addSample(unsigned pid, unsigned long long timestamp, unsigned smUtil) {
			fn<void (*)(unsigned, unsigned long long, unsigned)>("fake_nvml_add_sample")(pid, timestamp, smUtil);
		}
		void setProcessError(int err) { fn<void (*)(int)>("fake_nvml_set_process_error")(err); }
		void setSampleError(int err) { fn<void (*)(int)>("fake_nvml_set_sample_error")(err); }
	};

	struct Measured {
		tirex::NVMLStats stats;
		explicit Measured(int64_t pid = trackedPid) : stats(tirex::TrackingTarget{.pid = pid}) {
			stats.requestMeasures({TIREX_GPU_USED_PROCESS_PERCENT, TIREX_GPU_VRAM_USED_PROCESS_MB});
		}
		const tirex::TimeSeries<unsigned>& series(tirexMeasure measure) {
			static tirex::Stats current;
			current = stats.getStats();
			return std::get<std::reference_wrapper<const tirex::TimeSeries<unsigned>>>(current.at(measure));
		}
		const tirex::TimeSeries<unsigned>& vram() { return series(TIREX_GPU_VRAM_USED_PROCESS_MB); }
		const tirex::TimeSeries<unsigned>& util() { return series(TIREX_GPU_USED_PROCESS_PERCENT); }
	};
} // namespace

TEST_CASE("NVMLStats process VRAM only counts tracked pids", "[NVMLStats]") {
	Fake fake;
	fake.reset();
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
	fake.reset();
	fake.addProcess(static_cast<unsigned>(getpid()), 50 * MB);
	fake.addProcess(otherPid, 900 * MB);

	Measured m{TIREX_PID_SELF};
	m.stats.step();
	CHECK(m.vram().maxValue() == 50);
}

TEST_CASE("NVMLStats retries when more processes run than the initial buffer holds", "[NVMLStats]") {
	Fake fake;
	fake.reset();
	for (unsigned pid = 1000; pid < 1040; ++pid)
		fake.addProcess(pid, 1 * MB);
	fake.addProcess(trackedPid, 10 * MB);

	Measured m;
	m.stats.step();
	CHECK(m.vram().maxValue() == 10);
}

TEST_CASE("NVMLStats process utilization uses newest sample per pid, capped at 100", "[NVMLStats]") {
	Fake fake;
	fake.reset();
	fake.addSample(trackedPid, 10, 20);
	fake.addSample(trackedPid, 20, 60); // newest for the tracked pid wins
	fake.addSample(otherPid, 20, 99);	// ignored

	Measured m;
	m.stats.step();
	CHECK(m.util().maxValue() == 60);

	// Values above 100% (e.g. summed over subprocesses) are capped
	fake.addSample(trackedPid, 30, 250);
	m.stats.step();
	CHECK(m.util().maxValue() == 100);
}

TEST_CASE("NVMLStats does not reuse already seen utilization samples", "[NVMLStats]") {
	Fake fake;
	fake.reset();
	fake.addSample(trackedPid, 10, 80);

	Measured m;
	m.stats.step();
	m.stats.step(); // no new samples: the GPU was idle for the tracked process
	auto [timepoints, values] = m.util().timeseries();
	(void)timepoints;
	REQUIRE(values.size() == 2);
	CHECK(values[0] == 80);
	CHECK(values[1] == 0);
}

TEST_CASE("NVMLStats records nothing when the process queries fail", "[NVMLStats]") {
	Fake fake;
	fake.reset();
	fake.setProcessError(NVML_ERROR_NOT_SUPPORTED);
	fake.setSampleError(NVML_ERROR_NOT_SUPPORTED);

	Measured m;
	m.stats.step();
	m.stats.step();
	CHECK(m.vram().size() == 0);
	CHECK(m.util().size() == 0);
}

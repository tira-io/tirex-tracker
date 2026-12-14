#ifndef STATS_NVMLStatsSTATS_HPP
#define STATS_NVMLStatsSTATS_HPP

#include "../timeseries.hpp"
#include "provider.hpp"

#include <nvml/nvml.h>

#include <vector>

namespace tirex {
	class NVMLStats final : public StatsProvider {
	private:
		struct Device {
			nvmlDevice_t nvDevice;
			/** Timestamp of the latest consumed NVML utilization sample, in microseconds since the Unix epoch. */
			unsigned long long lastSampleTimestamp;
		};
		struct {
			const bool supported;
			std::vector<Device> devices;
			TimeSeries<unsigned> vramUsageTotal{300, TIREX_AGG_MAX};   /** \todo make agg configurable */
			TimeSeries<unsigned> vramUsageProcess{300, TIREX_AGG_MAX}; /** \todo make agg configurable */
			TimeSeries<unsigned> utilizationTotal{300, TIREX_AGG_MAX}; /** \todo make agg configurable */
			TimeSeries<unsigned> utilizationProcess{300, TIREX_AGG_MAX}; /** \todo make agg configurable */
		} nvml;
		/** The tracked process(es). Owned by the caller, who must keep it alive longer than this provider. */
		const TrackingTarget& target;
		/** Buffers reused across devices and polls to avoid reallocations. */
		std::vector<nvmlProcessInfo_t> processInfos;
		std::vector<nvmlProcessUtilizationSample_t> utilizationSamples;

		/** @brief Collects the VRAM usage and utilization of the whole system. */
		void collectSystemMetrics();
		/**
		 * @brief Collects VRAM usage and utilization of the tracked processes.
		 * @details Only does work if a process measure is enabled. VRAM is the sum over all devices and only counts
		 * compute processes. Utilization is the sum over all devices of the (at most 100%) utilization of the tracked
		 * processes on that device, so it can exceed 100% on multi-GPU systems (like CPU utilization over multiple
		 * cores). If a query fails for any device, nothing is recorded for that poll rather than a partial aggregate.
		 *
		 * NVML reports PIDs as seen from the host's PID namespace. Inside a container with its own PID namespace the
		 * tracked PIDs may therefore not match and the process measures could stay at 0 (the system-wide measures
		 * remain valid).
		 */
		void collectProcessMetrics();

	public:
		explicit NVMLStats(const TrackingTarget& target);
		explicit NVMLStats(const TrackingTarget&&) = delete; // The target must outlive the provider

		std::set<tirexMeasure> providedMeasures() noexcept override;
		void start() override;
		void step() override;
		Stats getStats() override;
		Stats getInfo() override;

		static constexpr const char* description = "Collects GPU related metrics for NVIDIA GPUs.";
		static const char* version;
		static const std::set<tirexMeasure> measures;
	};
} // namespace tirex

#endif
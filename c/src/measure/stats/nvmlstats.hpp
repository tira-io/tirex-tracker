#ifndef STATS_NVMLStatsSTATS_HPP
#define STATS_NVMLStatsSTATS_HPP

#include "../timeseries.hpp"
#include "provider.hpp"

#include <unordered_map>
#include <vector>

using nvmlDevice_t = struct nvmlDevice_st*;

namespace tirex {
	class NVMLStats final : public StatsProvider {
	private:
		struct {
			const bool supported;
			std::vector<nvmlDevice_t> devices;
			TimeSeries<unsigned> vramUsageTotal{300, TIREX_AGG_MAX};   /** \todo make agg configurable */
			TimeSeries<unsigned> vramUsageProcess{300, TIREX_AGG_MAX}; /** \todo make agg configurable */
			TimeSeries<unsigned> utilizationTotal{300, TIREX_AGG_MAX}; /** \todo make agg configurable */
			TimeSeries<unsigned> utilizationProcess{300, TIREX_AGG_MAX}; /** \todo make agg configurable */
			std::unordered_map<nvmlDevice_t, unsigned long long> lastSeenProcessSampleTimestamps;
		} nvml;
		TrackingTarget target;

		/** @brief The PIDs of the tracked process (and its subprocesses if requested) as of now. */
		std::vector<int64_t> trackedPids() const;

	public:
		explicit NVMLStats(const TrackingTarget& target = {});

		std::set<tirexMeasure> providedMeasures() noexcept override;
		void start() override;
		void step() override;
		void stepProcess();
		Stats getStats() override;
		Stats getInfo() override;

		static constexpr const char* description = "Collects GPU related metrics for NVIDIA GPUs.";
		static const char* version;
		static const std::set<tirexMeasure> measures;
	};
} // namespace tirex

#endif
#include <tirex_tracker.h>

#include "logging.hpp"
#include "measure/stats/provider.hpp"
#include "measure/utils/rangeutils.hpp"

#include <cassert>
#include <cstring>
#include <future>
#include <iostream>
#include <sstream>
#include <thread>
#include <vector>

struct tirexMeasureHandle_st final {
	/** Declared first so that it outlives the providers, which refer to it. */
	std::unique_ptr<tirex::TrackingTarget> target;
	size_t pollIntervalMs;
	const std::vector<std::unique_ptr<tirex::StatsProvider>> providers;
	std::thread monitorthread;
	std::promise<void> signal;

	tirexMeasureHandle_st(tirexMeasureHandle_st& other) = delete;

	explicit tirexMeasureHandle_st(
			std::unique_ptr<tirex::TrackingTarget>&& _target,
			std::vector<std::unique_ptr<tirex::StatsProvider>>&& _providers, size_t pollIntervalMs
	) noexcept
			: target(std::move(_target)), pollIntervalMs(pollIntervalMs), providers(std::move(_providers)) {
		// Start measuring
		tirex::log::info("measure", "Start Measuring");
		for (auto& provider : providers)
			provider->start();

		monitorthread = std::thread(tirexMeasureHandle_st::monitorThread, this);
	}

	tirex::Stats stop() {
		signal.set_value();
		monitorthread.join();

		// Stop measuring
		// Uncomment once range support can be assumed
		// for (auto& provider : providers | std::views::reverse)
		//	provider->stop();
		for (auto it = providers.rbegin(); it != providers.rend(); ++it)
			(*it)->stop();

		// Collect statistics and print them
		tirex::Stats stats{};
		for (auto& provider : providers)
			stats.merge(std::move(provider->getStats()));
		return stats;
	}

	static void monitorThread(tirexMeasureHandle_st* self) {
		auto future = self->signal.get_future();
		std::chrono::milliseconds intervall{self->pollIntervalMs};
		do {
			self->target->updateTrackedPids(); // Walk the process tree once per tick, before the providers use it
			for (auto& provider : self->providers)
				provider->step();
		} while (future.wait_for(intervall) != std::future_status::ready);
	}
};

static tirexError initProviders(
		const tirexMeasureConf* measures, std::vector<std::unique_ptr<tirex::StatsProvider>>& providers,
		const tirex::TrackingTarget& target
) {
	std::set<tirexMeasure> tirexset;
	for (auto conf = measures; conf->source != tirexMeasure::TIREX_MEASURE_INVALID; ++conf) {
		auto [it, inserted] = tirexset.insert(conf->source); /** \todo implement conf->aggregate support **/
		if (!inserted) {
			tirex::log::warn(
					"tracker", "The measure {} was requested more than once", static_cast<signed>(conf->source)
			);
			tirex::abort(tirexLogLevel::WARN, "A measure was requested multiple times");
		}
	}
	auto unmatched = tirex::initProviders(tirexset, providers, target);
	if (!unmatched.empty()) {
		tirex::log::warn("tracker", "Not all requested measures are associated with a data provider");
		tirex::log::warn("tracker", "Unmatched: {}", tirex::utils::join(unmatched));
		tirex::abort(tirexLogLevel::WARN, "An unsupported measure was requested");
	}
	return TIREX_SUCCESS;
}

tirexError tirexFetchInfo(tirexTrackingConf conf, tirexResult** result) {
	std::vector<std::unique_ptr<tirex::StatsProvider>> providers;
	tirex::TrackingTarget target{conf.pid, conf.trackSubprocesses};
	if (tirexError err; (err = initProviders(conf.measures, providers, target)) != TIREX_SUCCESS)
		return err;
	tirex::Stats stats{};
	for (auto& provider : providers)
		stats.merge(provider->getInfo());
	*result = createMsrResultFromStats(std::move(stats));
	return TIREX_SUCCESS;
}

tirexError tirexStartTracking(tirexTrackingConf conf, tirexMeasureHandle** handle) {
	std::vector<std::unique_ptr<tirex::StatsProvider>> providers;
	auto target = std::make_unique<tirex::TrackingTarget>(conf.pid, conf.trackSubprocesses);
	if (tirexError err; (err = initProviders(conf.measures, providers, *target)) != TIREX_SUCCESS)
		return err;
	*handle = new tirexMeasureHandle{std::move(target), std::move(providers), conf.pollIntervalMs};
	return TIREX_SUCCESS;
}

tirexError tirexStopTracking(tirexMeasureHandle* measure, tirexResult** result) {
	if (measure == nullptr)
		return TIREX_INVALID_ARGUMENT;
	auto res = measure->stop();
	*result = createMsrResultFromStats(std::move(res));
	delete measure;
	return TIREX_SUCCESS;
}

/**
 * @file mapRenderer.h
 * @brief Convert realtime and timetable data into LED frame transactions.
 */

#pragma once

#include <Arduino.h>
#include <FastLED.h>
#include <array>
#include <time.h>
#include <vector>

#if defined(TIMETABLE_SPEED)
#include "timetable.h"
#endif

/**
 * @brief Maps train positions and scheduled updates to LED colors.
 */
class MapRenderer {
  public:
	static constexpr size_t MaxRealtimeBlocks = 2000;  ///< Number of block-color slots used by realtime rendering.
	static constexpr uint32_t FastForwardSpeedScale = 1000U;  ///< Default accelerated timetable multiplier.

	/**
	 * @brief Render the current realtime map snapshot to an LED frame.
	 * @param epoch Current Unix timestamp used to choose pre/post block states.
	 * @param skipColorId0 If true, scheduled updates with color ID 0 are ignored.
	 */
	void drawRealtimeMap(time_t epoch, bool skipColorId0 = false);

#if defined(TIMETABLE_SPEED)
	static constexpr uint32_t SecondsPerDay = TimetableSecondsPerDay;

	/** @brief Calculate the accelerated time of day for a nonzero cycle length. */
	static uint32_t fastForwardSeconds(uint32_t elapsedMs, uint32_t first, uint32_t period) {
		const uint64_t elapsedSeconds = static_cast<uint64_t>(elapsedMs) * FastForwardSpeedScale / 1000;
		return first + elapsedSeconds % period;
	}

	/**
	 * @brief Render timetable train positions for a time of day.
	 * @param secondsSinceMidnight Seconds since midnight.
	 * @param routes Non-owning collection of routes to evaluate.
	 */
	void drawTimetableMap(uint32_t secondsSinceMidnight, RouteSpan<const TrainRoute*> routes);

	/**
	 * @brief Render an accelerated, looping timetable simulation.
	 * @param routes Non-owning collection of routes to evaluate.
	 * @param elapsedMs Milliseconds since the simulation started.
	 * @param first Start of the controller's simulation cycle.
	 * @param period Length of the controller's simulation cycle in seconds.
	 */
	void
	drawFastForwardTimetable(RouteSpan<const TrainRoute*> routes, uint32_t elapsedMs, uint32_t first, uint32_t period);

	/** @brief Get this map's accelerated timetable start and cycle length. */
	void fastForwardBounds(RouteSpan<const TrainRoute*> routes, uint32_t& first, uint32_t& period);
#endif

  private:
	/**
	 * @brief Set a block's color when the new color has sufficient priority.
	 *
	 * Higher color IDs replace lower IDs for the same block. The resolved color
	 * is submitted to the current LED frame.
	 * @param blockColorIds Highest color ID currently assigned to each block.
	 * @param block LED map block to update.
	 * @param colorId Candidate color-table index.
	 * @param colorTable Colors indexed by colorId.
	 */
	void setBlockColorId(std::array<uint8_t, MaxRealtimeBlocks>& blockColorIds,
	                     uint16_t block,
	                     int colorId,
	                     const std::vector<CRGB>& colorTable);

#if defined(TIMETABLE_SPEED)
	bool timetableSetup = false;        ///< True if timetable bounds have been calculated
	FastForwardCycle timetableCycle{};  ///< Cached controller timetable cycle
#endif
};

/**
 * @brief Global map renderer instance
 */
extern MapRenderer renderer;
#include "dailySchedule.h"
#include "brightness.h"
#include "ledStorageSync.h"

DailyScheduleManager dailyScheduleManager;

namespace {
constexpr size_t TIMEZONE_MAX_LENGTH = 63;

// newlib's setenv leaks the old value whenever the new one is longer, so TZ is given
// a full-length buffer once and then overwritten in place.
void applyTimezone(const char* timezone) {
	static char* value = nullptr;
	if (value == nullptr) {
		char placeholder[TIMEZONE_MAX_LENGTH + 1];
		memset(placeholder, 'X', TIMEZONE_MAX_LENGTH);
		placeholder[TIMEZONE_MAX_LENGTH] = '\0';
		setenv("TZ", placeholder, 1);
		value = getenv("TZ");
	}
	strlcpy(value, timezone, TIMEZONE_MAX_LENGTH + 1);
	tzset();
}
}  // namespace

void DailyScheduleManager::begin() {
	std::lock_guard<std::mutex> lock(scheduleMutex);
	Preferences localPreferences;
	xSemaphoreTake(fastLEDPreferencesMutex, portMAX_DELAY);
	localPreferences.begin("dailySchedule", true);
	for (uint8_t entryIndex = 0; entryIndex < DAILY_SCHEDULE_ENTRY_COUNT; entryIndex++) {
		const String prefix = "entry" + String(entryIndex);
		entries[entryIndex].enabled = localPreferences.getBool((prefix + "Enabled").c_str(), false);
		entries[entryIndex].minuteOfDay = localPreferences.getUShort((prefix + "Minute").c_str(), 0);
		entries[entryIndex].turnOn = localPreferences.getBool((prefix + "TurnOn").c_str(), true);
		const uint8_t modeValue = localPreferences.getUChar((prefix + "Mode").c_str(), REALTIME_MODE);
		entries[entryIndex].mode = modeValue < NUM_MODES ? static_cast<Mode>(modeValue) : REALTIME_MODE;
	}
	timezone = localPreferences.getString("timezone", "");
	localPreferences.end();
	xSemaphoreGive(fastLEDPreferencesMutex);

	if (!isValidTimezone(timezone)) {
		timezone = "";
	}
	if (!isValidSchedule(entries)) {
		Serial.println("Invalid daily schedule in Preferences; using an empty schedule");
		entries = {};
	}
}

bool DailyScheduleManager::requestSchedule(
    const std::array<DailyScheduleEntry, DAILY_SCHEDULE_ENTRY_COUNT>& requestedEntries,
    const String& requestedTimezone) {
	if (!isValidSchedule(requestedEntries) || !isValidTimezone(requestedTimezone)) {
		return false;
	}

	std::lock_guard<std::mutex> lock(scheduleMutex);
	entries = requestedEntries;
	timezone = requestedTimezone;
	saveLocked();
	return true;
}

String DailyScheduleManager::getTimezone() const {
	std::lock_guard<std::mutex> lock(scheduleMutex);
	return timezone;
}

bool DailyScheduleManager::isValidTimezone(const String& timezone) {
	if (timezone.length() > TIMEZONE_MAX_LENGTH) {
		return false;
	}
	for (size_t index = 0; index < timezone.length(); index++) {
		const char character = timezone[index];
		if (!isalnum(static_cast<unsigned char>(character)) && strchr("+-:,./<>", character) == nullptr) {
			return false;
		}
	}
	return true;
}

void DailyScheduleManager::getSchedule(
    std::array<DailyScheduleEntry, DAILY_SCHEDULE_ENTRY_COUNT>& requestedEntries) const {
	std::lock_guard<std::mutex> lock(scheduleMutex);
	requestedEntries = entries;
}

void DailyScheduleManager::update(time_t epoch) {
	// Unix time near zero means NTP has not supplied a reliable wall clock yet.
	if (epoch < 100000) {
		return;
	}

	const time_t currentMinute = epoch / 60;
	std::array<DailyScheduleEntry, DAILY_SCHEDULE_ENTRY_COUNT> currentEntries;
	String scheduleTimezone;
	{
		std::lock_guard<std::mutex> lock(scheduleMutex);
		if (currentMinute == lastProcessedMinute) {
			return;
		}
		lastProcessedMinute = currentMinute;
		currentEntries = entries;
		scheduleTimezone = timezone;
	}

	// Schedule times follow the browser's timezone (with its own DST rules), not the map's.
	// This runs on the main loop, the only other localtime user, so swapping TZ briefly is safe.
	struct tm localTime;
	bool converted;
	if (scheduleTimezone.isEmpty()) {
		converted = localtime_r(&epoch, &localTime) != nullptr;
	} else {
		applyTimezone(scheduleTimezone.c_str());
		converted = localtime_r(&epoch, &localTime) != nullptr;
		applyTimezone(TIMEZONE);
	}
	if (!converted) {
		return;
	}

	const uint16_t minuteOfDay = localTime.tm_hour * 60 + localTime.tm_min;
	for (const DailyScheduleEntry& entry : currentEntries) {
		if (!entry.enabled || entry.minuteOfDay != minuteOfDay) {
			continue;
		}

		if (entry.turnOn) {
			// Set the mode before power is enabled so the first visible frame uses it.
			modeManager.requestMode(entry.mode);
		}
		brightnessManager.setPower(entry.turnOn);
		Serial.printf("Daily schedule: turning %s at %02u:%02u\n",
		              entry.turnOn ? "on" : "off",
		              entry.minuteOfDay / 60,
		              entry.minuteOfDay % 60);
	}
}

bool DailyScheduleManager::isValidSchedule(
    const std::array<DailyScheduleEntry, DAILY_SCHEDULE_ENTRY_COUNT>& requestedEntries) const {
	bool hasPreviousEnabledEntry = false;
	uint16_t previousMinute = 0;
	for (const DailyScheduleEntry& entry : requestedEntries) {
		if (entry.minuteOfDay >= 24 * 60 || entry.mode < REALTIME_MODE || entry.mode >= NUM_MODES) {
			return false;
		}
		if (!entry.enabled) {
			continue;
		}
		if (hasPreviousEnabledEntry && entry.minuteOfDay <= previousMinute) {
			return false;
		}
		previousMinute = entry.minuteOfDay;
		hasPreviousEnabledEntry = true;
	}
	return true;
}

void DailyScheduleManager::saveLocked() {
	Preferences localPreferences;
	xSemaphoreTake(fastLEDPreferencesMutex, portMAX_DELAY);
	localPreferences.begin("dailySchedule", false);
	localPreferences.putString("timezone", timezone);
	for (uint8_t entryIndex = 0; entryIndex < DAILY_SCHEDULE_ENTRY_COUNT; entryIndex++) {
		const String prefix = "entry" + String(entryIndex);
		const DailyScheduleEntry& entry = entries[entryIndex];
		localPreferences.putBool((prefix + "Enabled").c_str(), entry.enabled);
		localPreferences.putUShort((prefix + "Minute").c_str(), entry.minuteOfDay);
		localPreferences.putBool((prefix + "TurnOn").c_str(), entry.turnOn);
		localPreferences.putUChar((prefix + "Mode").c_str(), static_cast<uint8_t>(entry.mode));
	}
	localPreferences.end();
	xSemaphoreGive(fastLEDPreferencesMutex);
}

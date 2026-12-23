#include <Arduino.h>
#include <FastLED.h>
#include <esp_freertos_hooks.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <time.h>

#if defined(FACTORY_TEST)
#include "factory.h"
#endif

#if defined(TIMETABLE_SPEED)
#include "timetable.h"
#endif

#include "brightness.h"
#include "buttons.h"
#include "dailySchedule.h"
#include "i2cBus.h"
#if defined(GPIO_EXPANDER)
#include "gpioExpander.h"
#endif
#include "mapLeds.h"
#include "mapRenderer.h"
#include "modeManager.h"
#include "moduleRole.h"
#include "network.h"
#include "statusLeds.h"
#include "systemInfo.h"

constexpr uint32_t LoopDelayMilliseconds = 30;
// Module maps wake early for button commands, so the loop can idle longer but stays responsive.
constexpr uint32_t ModuleLoopDelayMilliseconds = 10;

void applyCommand(ControlCommand command) {
	switch (command) {
		case CONTROL_BRIGHTNESS_DOWN: brightnessManager.decrease(); break;
		case CONTROL_BRIGHTNESS_UP: brightnessManager.increase(); break;
		case CONTROL_POWER:
			brightnessManager.toggle();
			if (brightnessManager.isOn()) {
				modeManager.requestTimerReset();
			}
			Serial.printf("Power %s\n", brightnessManager.isOn() ? "ON" : "OFF");
			break;
		case CONTROL_MODE_NEXT: modeManager.requestNextMode(); break;
		default: break;
	}
}

void onButton(ControlCommand command) {
#if defined(MODULE_TX)
	if (moduleRole.isChild()) {
		Serial.println("Child map: button sent to parent");
		moduleRole.sendCommand(command);
		return;
	}
#endif
	applyCommand(command);
}

void setup() {
	// Hardware Serial
	// Serial0.begin(115200);
	// Serial0.setDebugOutput(true);

	// USB Serial
	Serial.begin();
	Serial.setDebugOutput(true);
	Serial.setTxBufferSize(1024);  // Increase TX buffer size to reduce dropped characters
	// The I2C bus must be up before the light sensor, expander, or any other I2C user.
	i2cBus.begin();
#if defined(GPIO_EXPANDER)
	gpioExpander.begin();
#endif

	statusLeds.begin();

	mapLeds.begin();
	dailyScheduleManager.begin();

	modeManager.begin();

	// --- Setup Buttons ---
	buttons.add(BRIGHTNESS_DOWN_BUTTON, [] { onButton(CONTROL_BRIGHTNESS_DOWN); });
	buttons.add(BRIGHTNESS_UP_BUTTON, [] { onButton(CONTROL_BRIGHTNESS_UP); });
#if defined(MODE_BUTTON)
	buttons.add(POWER_BUTTON, [] { onButton(CONTROL_POWER); });
	buttons.add(MODE_BUTTON, [] { onButton(CONTROL_MODE_NEXT); });
#else
	buttons.add(POWER_BUTTON, [] { onButton(CONTROL_POWER); }, [] { onButton(CONTROL_MODE_NEXT); });
#endif
	buttons.begin();

	Serial.println(getSystemInfo());

#if defined(FACTORY_TEST) && defined(TIMETABLE_SPEED)
	if (factoryTestMode()) {
		modeManager.setMode(HIGH_SPEED_TIMETABLE_MODE);
	}
#endif

#if defined(MODULE_TX)
	moduleRole.begin(millis());
	network.setStandby(true);
#endif

	network.begin();

#if defined(TIMETABLE_SPEED) && defined(BETA_BUILD)
	const auto& routes = getAllRoutes();
	printTimetableSize(routes);
#endif
}

void loop() {
	unsigned long currentTime = millis();
	time_t epoch = time(nullptr);  // Get current time
	bool parentRole = true;

#if defined(MODULE_TX)
	moduleRole.update(currentTime);
	parentRole = moduleRole.isParent();
	network.setStandby(!parentRole);
#endif

	if (parentRole) {
		dailyScheduleManager.update(epoch);
#if defined(MODULE_TX)
		ControlCommand command;
		while (moduleRole.takeCommand(command)) {
			applyCommand(command);
		}
#endif
	}
	modeManager.processPendingModeRequest();
	network.setSystemState(
	    parentRole ? modeManager.getTargetNetworkMode() : NetworkMode::OFF, brightnessManager.isOn());

	if (modeManager.shouldDrawFrame(currentTime)) {
		modeManager.drawCurrentMode(epoch);
	}

#if defined(MODULE_TX)
	moduleRole.waitForEvent(ModuleLoopDelayMilliseconds);
#else
	vTaskDelay(pdMS_TO_TICKS(LoopDelayMilliseconds));
#endif
}
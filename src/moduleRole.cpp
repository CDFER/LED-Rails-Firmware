/**
 * @file moduleRole.cpp
 * @brief Role selection and state hand-off between a parent map and its children.
 */

#if defined(MODULE_TX)

#include "moduleRole.h"
#include <esp_system.h>
#include <sys/time.h>
#include <time.h>
#include "brightness.h"
#include "modeManager.h"
#include "network.h"

namespace {

constexpr uint32_t BOOT_WINDOW_MS = 1000;
// A downstream connector that has been silent this long has nothing plugged in to relay to.
constexpr uint32_t CHILD_TIMEOUT_MS = 3000;
// Time-slice with the WiFi task so a reconnect cannot starve the link on single-core boards.
constexpr UBaseType_t LINK_TASK_PRIORITY = configMAX_PRIORITIES - 2;
constexpr uint32_t LINK_TASK_STACK_BYTES = 4096;
// The one free UART listens to whichever downstream connector is active. The other pin is watched for edges.
constexpr int8_t DOWNSTREAM_RX_PINS[] = { MODULE_DOWN_RX2, MODULE_DOWN_RX1 };
constexpr UBaseType_t COMMAND_QUEUE_LENGTH = 8;
// Parents without a synced clock report a time near 1970, which children must not adopt.
constexpr uint32_t MIN_VALID_UNIX_TIME = 1700000000;
constexpr int64_t CLOCK_TOLERANCE_US = 50000;

TaskHandle_t linkTaskForIsr = nullptr;
volatile uint8_t edgeIndex = 0;

void* indexArg(uint8_t index) {
	return reinterpret_cast<void*>(static_cast<uintptr_t>(index));
}

// Runs on a falling edge of the idle downstream pin. Wakes the link task to move the UART onto that pin.
void IRAM_ATTR onIdleEdge(void* arg) {
	edgeIndex = static_cast<uint8_t>(reinterpret_cast<uintptr_t>(arg));
	BaseType_t woken = pdFALSE;
	vTaskNotifyGiveFromISR(linkTaskForIsr, &woken);
	if (woken == pdTRUE) {
		portYIELD_FROM_ISR();
	}
}

class Locked {
  public:
	explicit Locked(SemaphoreHandle_t mutex) : mutex(mutex) {
		xSemaphoreTake(mutex, portMAX_DELAY);
	}
	~Locked() {
		xSemaphoreGive(mutex);
	}

  private:
	SemaphoreHandle_t mutex;
};

}  // namespace

ModuleRole moduleRole;

ModuleRole::ModuleRole()
    : downstreamPort(Serial0, DOWNSTREAM_RX_PINS[0], -1, MODULE_BAUD),
      upPort(Serial1, MODULE_UP_RX, MODULE_TX, MODULE_BAUD), link(upPort), upstream(upPort, true),
      downstream(downstreamPort, false), parent(link), outbound(link), mapSender(link),
      mapReceiver(ModuleMap::mapKey(CITY_CODE, BACKEND_VERSION)) {}

void ModuleRole::begin(uint32_t nowMs) {
	bootMs = nowMs;
	loopTaskHandle = xTaskGetCurrentTaskHandle();
	downstreamPort.begin();
	upPort.begin();
	lock = xSemaphoreCreateMutex();
	commands = xQueueCreate(COMMAND_QUEUE_LENGTH, sizeof(ControlCommand));
	xTaskCreate(linkTask, "moduleLink", LINK_TASK_STACK_BYTES, this, LINK_TASK_PRIORITY, &linkTaskHandle);
	linkTaskForIsr = linkTaskHandle;
	pinMode(DOWNSTREAM_RX_PINS[1], INPUT_PULLUP);
	attachInterruptArg(DOWNSTREAM_RX_PINS[1], onIdleEdge, indexArg(1), FALLING);
}

void ModuleRole::waitForEvent(uint32_t maxMs) {
	ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(maxMs));
}

void ModuleRole::wakeLoop() {
	xTaskNotifyGive(loopTaskHandle);
}

void ModuleRole::wakeLink() {
	xTaskNotifyGive(linkTaskHandle);
}

void ModuleRole::sendCommand(ControlCommand command) {
	bool queued;
	{
		const Locked guard(lock);
		queued = outbound.push(command);
	}
	wakeLink();
	if (!queued) {
		Serial.printf("Command %u dropped, queue full\n", command);
	}
}

bool ModuleRole::takeCommand(ControlCommand& command) {
	return xQueueReceive(commands, &command, 0) == pdTRUE;
}

// ---- Link task: owns every frame ----

void ModuleRole::linkTask(void* arg) {
	ModuleRole& self = *static_cast<ModuleRole*>(arg);
	for (;;) {
		// Wakes on an edge from the idle pin or a queued command, or once per tick to drain.
		ulTaskNotifyTake(pdTRUE, 1);
		self.followEdge();
		const Locked guard(self.lock);
		self.tick(millis());
	}
}

void ModuleRole::tick(uint32_t nowMs) {
	drain(upstream, nowMs);
	drain(downstream, nowMs);

	if (child.linked(nowMs)) {
		outbound.update(nowMs);
		if (mapRequests.due(nowMs)) {
			mapRequests.sent(nowMs, esp_random());
			if (!ModuleMap::sendRequest(link, CITY_CODE, BACKEND_VERSION, mapReceiver.has())) {
				Serial.println("Failed to send module map request");
			}
		}
	} else if (currentRole == ModuleRoleState::PARENT) {
		parent.update(nowMs);
		mapSender.update(nowMs);
	}
}

void ModuleRole::followEdge() {
	const uint8_t target = edgeIndex;
	if (target == listenIndex) {
		return;
	}
	detachInterrupt(DOWNSTREAM_RX_PINS[target]);
	downstreamPort.setRxPin(DOWNSTREAM_RX_PINS[target]);
	pinMode(DOWNSTREAM_RX_PINS[listenIndex], INPUT_PULLUP);
	attachInterruptArg(DOWNSTREAM_RX_PINS[listenIndex], onIdleEdge, indexArg(listenIndex), FALLING);
	listenIndex = target;
}

void ModuleRole::drain(ModuleInput& input, uint32_t nowMs) {
	while (input.poll()) {
		route(input, nowMs);
	}
}

bool ModuleRole::hasChild(uint32_t nowMs) const {
	return childSeen && nowMs - lastChildMs < CHILD_TIMEOUT_MS;
}

void ModuleRole::route(ModuleInput& input, uint32_t nowMs) {
	const ModuleCodec::Message& message = input.message();
	if (input.upstream()) {
		if (outbound.handleAck(message)) {
			return;
		}
		// State and map frames flow down the tree. Relay them only when something is plugged in below,
		// because our transmit line also reaches the parent and would only add noise there.
		if (child.handle(message, nowMs)) {
			if (child.takeChanged()) {
				wakeLoop();
			}
			if (hasChild(nowMs)) {
				child.relay(link, millis());
			}
		} else if (mapReceiver.handle(message)) {
			if (hasChild(nowMs)) {
				link.send(message.type, message.payload, message.length);
			}
			if (mapReceiver.ready()) {
				wakeLoop();
			}
		}
		return;
	}

	// Anything heard below means a map is plugged in there. Button commands and map requests flow up the tree.
	lastChildMs = nowMs;
	childSeen = true;
	if (message.type == ModuleSync::TYPE_COMMAND) {
		handleCommand(message, nowMs);
	} else if (message.type == ModuleMap::TYPE_REQUEST) {
		handleRequest(message, nowMs);
	}
}

void ModuleRole::handleRequest(const ModuleCodec::Message& message, uint32_t nowMs) {
	String city;
	String version;
	bool haveMap = false;
	if (!ModuleMap::decodeRequest(message, city, version, haveMap)) {
		return;
	}
	if (child.linked(nowMs)) {
		link.send(message.type, message.payload, message.length);
		return;
	}
	network.requestRelayMap(city, version, haveMap);
}

void ModuleRole::handleCommand(const ModuleCodec::Message& message, uint32_t nowMs) {
	ModuleSync::CommandReceiver::Frame frame;
	if (!ModuleSync::CommandReceiver::decode(message, frame)) {
		return;
	}
	if (!inbound.duplicate(frame)) {
		if (!deliver(frame.command, nowMs)) {
			// Not queued: stay silent so the sender retries.
			return;
		}
		inbound.remember(frame);
	}
	ModuleSync::CommandReceiver::acknowledge(link, frame);
}

// @return False when the command could not be queued.
bool ModuleRole::deliver(uint8_t command, uint32_t nowMs) {
	if (command >= CONTROL_COMMAND_COUNT) {
		return true;
	}
	if (child.linked(nowMs)) {
		return outbound.push(command);
	}
	const ControlCommand queued = static_cast<ControlCommand>(command);
	if (xQueueSend(commands, &queued, 0) != pdTRUE) {
		return false;
	}
	wakeLoop();
	return true;
}

// ---- Loop task: owns the display ----

void ModuleRole::update(uint32_t nowMs) {
	bool linked;
	ModuleSync::State remote;
	{
		const Locked guard(lock);
		linked = child.linked(millis());
		remote = child.state();
	}

	if (linked) {
		setRole(ModuleRoleState::CHILD);
		applyIfChanged(remote);
		syncClock(remote);
#if defined(TIMETABLE_SPEED)
		if (remote.mode == HIGH_SPEED_TIMETABLE_MODE) {
			modeManager.followFastForward(
			    remote.timetableElapsedMs, remote.timetableFirst, remote.timetablePeriod, remote.receivedMs);
		} else {
			modeManager.stopFollowingFastForward();
		}
#endif

		String json;
		{
			const Locked guard(lock);
			if (mapReceiver.ready()) {
				json = mapReceiver.take();
			}
		}
		if (json.length() > 0) {
			Serial.printf("Parent map received: %u bytes\n", json.length());
			network.parseLedMapUpdateJson(json);
		}
		return;
	}

	if (currentRole == ModuleRoleState::UNKNOWN && nowMs - bootMs < BOOT_WINDOW_MS) {
		return;
	}

	if (currentRole == ModuleRoleState::CHILD) {
#if defined(TIMETABLE_SPEED)
		modeManager.stopFollowingFastForward();
#endif
		modeManager.processPendingModeRequest();
		modeManager.setMode(REALTIME_MODE);
	}
	// Publish before taking the role so the first frame carries the real display state, not defaults.
	publishLocalState();
	setRole(ModuleRoleState::PARENT);
	{
		const Locked guard(lock);
		uint8_t command;
		while (uxQueueSpacesAvailable(commands) > 0 && outbound.take(command)) {
			const ControlCommand queued = static_cast<ControlCommand>(command);
			xQueueSend(commands, &queued, 0);
		}
	}
	feedRelayMap();
}

void ModuleRole::publishLocalState() {
	const uint8_t mode = static_cast<uint8_t>(modeManager.getCurrentMode());
	const uint8_t percent = brightnessManager.getBrightness();
	const bool power = brightnessManager.isOn();
	uint32_t first = 0;
	uint32_t period = 0;
#if defined(TIMETABLE_SPEED)
	modeManager.getFastForwardBounds(first, period);
#endif
	const Locked guard(lock);
	parent.setState(mode, percent, power, modeManager.getModeStartTime(), first, period);
}

void ModuleRole::feedRelayMap() {
	{
		const Locked guard(lock);
		if (!mapSender.idle(millis())) {
			return;
		}
	}
	uint16_t key = 0;
	uint8_t revision = 0;
	String json;
	if (network.nextRelayMap(relayCursor, key, revision, json)) {
		const Locked guard(lock);
		mapSender.load(std::move(json), key, revision);
	}
}

void ModuleRole::setRole(ModuleRoleState next) {
	const ModuleRoleState previous = currentRole;
	if (next == previous) {
		return;
	}
	if (next == ModuleRoleState::CHILD) {
		// Dark until the parent relays our map. The first request goes out at once.
		network.setStandby(true);
		network.clearMapData();
		const Locked guard(lock);
		mapReceiver.reset();
		mapRequests.requestNow();
	} else {
		if (previous == ModuleRoleState::CHILD) {
			// Dark until WiFi fetches a map. Presses the parent never acknowledged are applied here instead.
			network.clearMapData();
		}
		const Locked guard(lock);
		parent.publishSoon();
	}
	appliedValid = false;
	brightnessManager.setFollowingParent(next == ModuleRoleState::CHILD);
	{
		const Locked guard(lock);
		currentRole = next;
	}
	Serial.printf("Module role: %s\n", next == ModuleRoleState::CHILD ? "CHILD" : "PARENT");
}

void ModuleRole::applyIfChanged(const ModuleSync::State& state) {
	const bool modeChanged = !appliedValid || state.mode != applied.mode || state.mode != modeManager.getCurrentMode();
	if (modeChanged && state.mode < NUM_MODES) {
		modeManager.requestMode(static_cast<Mode>(state.mode));
	}
	if (appliedValid && state.sameDisplay(applied)) {
		return;
	}
	applied = state;
	appliedValid = true;
	Serial.printf(
	    "Parent state: mode %u, brightness %u, power %u\n", state.mode, state.brightness, state.power ? 1 : 0);

	brightnessManager.setBrightnessPercent(state.brightness);
	brightnessManager.setPower(state.power);
}

void ModuleRole::syncClock(const ModuleSync::State& state) {
	if (state.unixTime < MIN_VALID_UNIX_TIME) {
		return;
	}
	timeval local;
	gettimeofday(&local, nullptr);
	const int64_t remoteUs = static_cast<int64_t>(state.unixTime) * 1000000
	                         + static_cast<int64_t>(state.clockMillis + (millis() - state.receivedMs)) * 1000;
	const int64_t localUs = static_cast<int64_t>(local.tv_sec) * 1000000 + local.tv_usec;
	const int64_t drift = remoteUs - localUs;
	if (drift > -CLOCK_TOLERANCE_US && drift < CLOCK_TOLERANCE_US) {
		return;
	}
	const timeval tv = { static_cast<time_t>(remoteUs / 1000000), static_cast<suseconds_t>(remoteUs % 1000000) };
	if (settimeofday(&tv, nullptr) != 0) {
		Serial.println("Failed to sync clock from parent");
	}
}

#endif  // MODULE_TX

/**
 * @file moduleRole.h
 * @brief Chooses whether this map leads (parent) or follows (child) its neighbour.
 *
 * A map that hears a parent on its upstream connector becomes a child. A child
 * turns WiFi off, skips its schedule, and applies the parent's mode, brightness,
 * power, and time. A map that hears nothing after the boot window is a parent
 * and runs as a standalone map.
 *
 * Two tasks cooperate. The link task ticks every millisecond and owns every
 * frame: it receives, relays, acknowledges, retries, and publishes. The main
 * loop task owns the display: it applies received state, parses maps, and reads
 * the local display settings. They share state under a lock that the loop only
 * holds for a few instructions, and the link task wakes the loop when there is
 * something to do.
 */

#pragma once

#include <Arduino.h>

/** @brief Button actions. A child map sends these to its parent, which applies them. */
enum ControlCommand : uint8_t {
	CONTROL_BRIGHTNESS_DOWN,
	CONTROL_BRIGHTNESS_UP,
	CONTROL_POWER,
	CONTROL_MODE_NEXT,
	CONTROL_COMMAND_COUNT
};

#if defined(MODULE_TX)

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include "moduleLink.h"
#include "moduleProtocol.h"

enum class ModuleRoleState : uint8_t {
	UNKNOWN,  ///< Still listening during the boot window.
	PARENT,   ///< Owns WiFi, the schedule, and the display state.
	CHILD     ///< Follows the parent's display state.
};

class ModuleRole {
  public:
	ModuleRole();

	/** @brief Open the ports, start the boot window, and start the link task. Call from the loop task. */
	void begin(uint32_t nowMs);

	/** @brief Apply received state, take or drop the parent role, and publish local state. Loop task only. */
	void update(uint32_t nowMs);

	/** @brief Sleep up to maxMs, or until a command, state change, or map arrives. Loop task only. */
	void waitForEvent(uint32_t maxMs);

	bool isParent() const {
		return currentRole == ModuleRoleState::PARENT;
	}

	bool isChild() const {
		return currentRole == ModuleRoleState::CHILD;
	}

	/** @brief Send a button press up the tree. Called on a child, where it reaches the root. */
	void sendCommand(ControlCommand command);

	/** @brief Take the next command queued for this map. Called from the loop task on the parent. */
	bool takeCommand(ControlCommand& command);

  private:
	static void linkTask(void* arg);
	void tick(uint32_t nowMs);
	void drain(ModuleInput& input, uint32_t nowMs);
	void route(ModuleInput& input, uint32_t nowMs);
	void handleCommand(const ModuleCodec::Message& message, uint32_t nowMs);
	void handleRequest(const ModuleCodec::Message& message, uint32_t nowMs);
	bool deliver(uint8_t command, uint32_t nowMs);
	bool hasChild(uint32_t nowMs) const;
	void followEdge();
	void wakeLoop();
	void wakeLink();

	void setRole(ModuleRoleState next);
	void applyIfChanged(const ModuleSync::State& state);
	void syncClock(const ModuleSync::State& state);
	void publishLocalState();
	void feedRelayMap();

	// Begin order matters: the downstream port uses Serial0 with its TX left unset, and that
	// must start before upPort so GPIO21 ends up routed to Serial1's transmitter.
	HardwareModulePort downstreamPort;
	HardwareModulePort upPort;
	ModuleLink link;
	ModuleInput upstream;
	ModuleInput downstream;
	ModuleSync::SyncParent parent;
	ModuleSync::SyncChild child;
	ModuleSync::CommandSender outbound;
	ModuleSync::CommandReceiver inbound;
	ModuleMap::Sender mapSender;
	ModuleMap::Receiver mapReceiver;
	ModuleMap::RequestSchedule mapRequests;

	SemaphoreHandle_t lock = nullptr;  ///< Guards everything above and the members below that the link task touches.
	QueueHandle_t commands = nullptr;  ///< Button presses for this map, waiting for the loop task.
	TaskHandle_t linkTaskHandle = nullptr;
	TaskHandle_t loopTaskHandle = nullptr;
	volatile ModuleRoleState currentRole = ModuleRoleState::UNKNOWN;
	uint32_t bootMs = 0;
	uint32_t lastChildMs = 0;  ///< Last frame heard on a downstream connector.
	bool childSeen = false;
	uint8_t relayCursor = 0;  ///< Next relayed map slot to send on the parent.

	// Loop task only.
	ModuleSync::State applied;
	bool appliedValid = false;

	// Link task only.
	uint8_t listenIndex = 0;
};

extern ModuleRole moduleRole;

#endif  // MODULE_TX

/**
 * @file moduleProtocol.h
 * @brief Messages carried over the module link: display-state sync, button commands, and map relay.
 *
 * The parent publishes its mode, brightness, power, wall clock, and accelerated
 * timetable phase every
 * STATE_INTERVAL_MS, and at once when the display settings change. Each frame
 * is complete, so a lost frame is repaired by the next one. Relays count hops
 * in each state frame. A child with no state for LINK_TIMEOUT_MS (plus
 * HOP_TIMEOUT_MS per hop, so a relay can take over first) is unlinked and
 * should run standalone.
 *
 * Button presses travel up as TYPE_COMMAND frames: COMMAND | SEQ | SENDER_ID.
 * Each hop answers with TYPE_ACK | SEQ | SENDER_ID and the sender resends until
 * acknowledged, so a corrupted or colliding press is retried. SENDER_ID is
 * random per boot, so siblings that share a parent's transmit line never take
 * each other's acknowledgements. A repeated (SENDER_ID, SEQ) is acknowledged
 * but not applied again.
 *
 * Each child asks upward for its own map with a REQUEST frame: CITY_LEN u8 |
 * CITY | VERSION_LEN u8 | VERSION | HAVE_MAP u8. Relays pass requests up
 * unchanged. A request without the map moves it to the front of the root's
 * send order, so a map that was just plugged in is served first. Request
 * retries are jittered so siblings that start together do not stay in lockstep.
 *
 * The root sends the maps it holds down as chunks, one map after another and
 * then around again, so a late child catches up. Chunk payload: REVISION u8 |
 * INDEX u16 | COUNT u16 | KEY u16 | DATA[...]. KEY identifies the map (see
 * mapKey). Every node relays all chunks, and a receiver keeps only its own key.
 * It ignores a revision it has already applied, so repeats are harmless.
 *
 * Handlers return true when they consumed the message. The caller owns the receive loop.
 */

#pragma once

#include <Arduino.h>
#include "moduleLink.h"

namespace ModuleSync {

constexpr uint8_t TYPE_STATE = 0x01;
constexpr uint8_t TYPE_ACK = 0x02;
constexpr uint8_t TYPE_COMMAND = 0x04;
constexpr uint8_t STATE_LENGTH = 22;
constexpr uint8_t COMMAND_LENGTH = 4;
constexpr uint8_t ACK_LENGTH = 3;
constexpr uint32_t STATE_INTERVAL_MS = 50;
constexpr uint32_t LINK_TIMEOUT_MS = 200;
constexpr uint32_t HOP_TIMEOUT_MS = 100;
constexpr uint32_t COMMAND_RETRY_MS = 30;
constexpr uint32_t COMMAND_RETRY_JITTER_MS = 20;
constexpr uint8_t COMMAND_QUEUE_LENGTH = 8;

/** @brief Display settings the root sends to followers. */
struct State {
	uint8_t mode = 0;
	/** Brightness percent, 0-100. */
	uint8_t brightness = 0;
	bool power = false;
	/** Unix time in seconds. Children without WiFi use it to keep their clock for timetable modes. */
	uint32_t unixTime = 0;
	/** Relays between the root and the sender of this frame. */
	uint8_t hops = 0;
	uint16_t clockMillis = 0;
	uint32_t timetableElapsedMs = 0;
	uint32_t timetableFirst = 0;
	uint32_t timetablePeriod = 0;
	/** Local receive timestamp; not transmitted. */
	uint32_t receivedMs = 0;

	bool sameDisplay(const State& other) const {
		return mode == other.mode && brightness == other.brightness && power == other.power;
	}
};

/** @brief Publishes the parent's display state. */
class SyncParent {
  public:
	explicit SyncParent(ModuleLink& transport);

	/** @param brightness Brightness percent, 0-100. A change in mode, brightness, or power is sent at once. */
	void setState(uint8_t mode,
	              uint8_t brightness,
	              bool power,
	              uint32_t modeStartMs,
	              uint32_t timetableFirst,
	              uint32_t timetablePeriod);

	/** @brief Send the state when it changed or STATE_INTERVAL_MS has passed. */
	void update(uint32_t nowMs);

	/** @brief Send the next state without waiting, for example right after taking the parent role. */
	void publishSoon() {
		due = true;
	}

  private:
	ModuleLink& transport;
	State current;
	uint32_t modeStartMs = 0;
	uint32_t lastPublishMs = 0;
	bool due = true;
};

/**
 * @brief Sends button commands one at a time. The head is resent until it is acknowledged.
 *
 * Commands are never dropped on a timeout. The owner stops sending when the
 * link is lost and hands the queue back with take().
 */
class CommandSender {
  public:
	explicit CommandSender(ModuleLink& transport);

	/** @return False when the queue is full. */
	bool push(uint8_t command);

	/** @brief Send or resend the head command when its retry time has passed. */
	void update(uint32_t nowMs);

	/** @return True when the message was an ACK. The head is removed when its sequence and sender match. */
	bool handleAck(const ModuleCodec::Message& message);

	/** @brief Remove the oldest queued command. @return False when the queue is empty. */
	bool take(uint8_t& command);

  private:
	ModuleLink& transport;
	uint8_t pending[COMMAND_QUEUE_LENGTH] = {};
	uint8_t count = 0;
	uint8_t nextSeq = 0;
	uint8_t inFlightSeq = 0;
	uint16_t senderId;
	uint32_t retryAtMs = 0;
	bool inFlight = false;
};

/** @brief Decodes and acknowledges commands from below, and spots resends. */
class CommandReceiver {
  public:
	struct Frame {
		uint8_t command = 0;
		uint8_t seq = 0;
		uint16_t senderId = 0;
	};

	/** @return True when the message is a well-formed command. */
	static bool decode(const ModuleCodec::Message& message, Frame& frame);

	/** @return True when this frame was already accepted, so it is a resend. */
	bool duplicate(const Frame& frame) const;

	/** @brief Record a frame as accepted. */
	void remember(const Frame& frame);

	static void acknowledge(ModuleLink& transport, const Frame& frame);

  private:
	static constexpr uint8_t SENDERS = 4;
	Frame last[SENDERS];
	bool used[SENDERS] = {};
	uint8_t victim = 0;
};

/** @brief Receives the parent's display state. */
class SyncChild {
  public:
	/** @return True when the message was a state frame. */
	bool handle(const ModuleCodec::Message& message, uint32_t nowMs);

	/**
	 * @return True when a state frame arrived within LINK_TIMEOUT_MS, extended per hop.
	 * Expiry is latched: the link stays down until the next state frame, so the millisecond
	 * counter can wrap without bringing back a parent that has gone away.
	 */
	bool linked(uint32_t nowMs);

	/** @return True once if the last state frame changed the display settings. */
	bool takeChanged() {
		const bool was = changed;
		changed = false;
		return was;
	}

	/** @brief Pass the latest state on to our own children, one hop further from the root. */
	void relay(ModuleLink& transport, uint32_t nowMs) const;

	const State& state() const {
		return remote;
	}

  private:
	State remote;
	bool stateSeen = false;
	bool changed = false;
	uint32_t lastStateMs = 0;
};

}  // namespace ModuleSync

namespace ModuleMap {

constexpr uint8_t TYPE_MAP = 0x03;
constexpr uint8_t TYPE_REQUEST = 0x05;
constexpr uint8_t CHUNK_HEADER_LENGTH = 7;
constexpr uint8_t CHUNK_DATA_LENGTH = ModuleCodec::MAX_PAYLOAD - CHUNK_HEADER_LENGTH;
constexpr uint8_t NAME_MAX_LENGTH = 16;
constexpr uint32_t CHUNK_INTERVAL_MS = 10;
constexpr uint32_t TRANSFER_GAP_MS = 500;
constexpr uint32_t REQUEST_INTERVAL_MS = 500;
constexpr uint32_t REQUEST_JITTER_MS = 250;

/** @brief Spread repeated requests from maps that join at the same time. */
class RequestSchedule {
  public:
	bool due(uint32_t nowMs) const {
		return !waiting || static_cast<int32_t>(nowMs - nextMs) >= 0;
	}

	void sent(uint32_t nowMs, uint32_t randomValue) {
		nextMs = nowMs + REQUEST_INTERVAL_MS + randomValue % REQUEST_JITTER_MS;
		waiting = true;
	}

	void requestNow() {
		waiting = false;
	}

  private:
	uint32_t nextMs = 0;
	bool waiting = false;
};

/** @return 16-bit key that identifies a city and version. Collisions are possible, so callers must check. */
uint16_t mapKey(const String& city, const String& version);

/** @brief Ask upward for a map. Names are lowercase letters, digits, and '-', up to NAME_MAX_LENGTH. */
bool sendRequest(ModuleLink& transport, const String& city, const String& version, bool haveMap);

/** @return True when the frame is a well-formed request. Fills city, version, and whether the child already has the map. */
bool decodeRequest(const ModuleCodec::Message& message, String& city, String& version, bool& haveMap);

/** @brief Sends one map snapshot as a sequence of chunks. */
class Sender {
  public:
	explicit Sender(ModuleLink& transport);

	/** @return True when no transfer is running and the previous one ended at least TRANSFER_GAP_MS ago. */
	bool idle(uint32_t nowMs) const {
		return !sending && nowMs - lastChunkMs >= TRANSFER_GAP_MS;
	}

	/** @brief Start sending a snapshot. Call only when idle() is true and json is not empty. */
	void load(String&& json, uint16_t snapshotKey, uint8_t revision);

	/** @brief Send the next chunk when CHUNK_INTERVAL_MS has passed. */
	void update(uint32_t nowMs);

  private:
	ModuleLink& transport;
	String json;
	uint16_t key = 0;
	uint8_t revision = 0;
	uint16_t nextIndex = 0;
	uint16_t chunkCount = 0;
	uint32_t lastChunkMs = 0;
	bool sending = false;
};

/** @brief Reassembles the map for one key from chunks and reports when a new one is complete. */
class Receiver {
  public:
	explicit Receiver(uint16_t mapKeyValue);

	/** @return True when the message was a map chunk, even for another key, so it can be relayed. */
	bool handle(const ModuleCodec::Message& message);

	/** @return True when a complete map is waiting to be taken. */
	bool ready() const {
		return complete;
	}

	/** @return True when a map has been received since the last reset(). */
	bool has() const {
		return applied;
	}

	/** @brief Return the completed map JSON and clear the ready flag. */
	String take();

	/** @brief Drop any partial map and forget the applied revision. */
	void reset();

  private:
	uint16_t key;
	String buffer;
	uint16_t chunkCount = 0;
	uint16_t nextIndex = 0;
	uint8_t revision = 0;  ///< Revision of the transfer being assembled.
	bool assembling = false;
	bool complete = false;
	bool applied = false;
	uint8_t appliedRevision = 0;
};

}  // namespace ModuleMap

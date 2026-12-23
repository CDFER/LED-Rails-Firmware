/**
 * @file moduleProtocol.cpp
 * @brief Implementation of the state sync, button commands, and map relay between modular maps.
 */

#include "moduleProtocol.h"
#include <esp_system.h>
#include <string.h>
#include <sys/time.h>

namespace {

void writeUint32(uint8_t* out, uint32_t value) {
	out[0] = static_cast<uint8_t>(value >> 24);
	out[1] = static_cast<uint8_t>(value >> 16);
	out[2] = static_cast<uint8_t>(value >> 8);
	out[3] = static_cast<uint8_t>(value);
}

uint32_t readUint32(const uint8_t* in) {
	return (static_cast<uint32_t>(in[0]) << 24) | (static_cast<uint32_t>(in[1]) << 16)
	       | (static_cast<uint32_t>(in[2]) << 8) | in[3];
}

void encodeState(const ModuleSync::State& state, uint8_t* out) {
	out[0] = state.mode;
	out[1] = state.brightness;
	out[2] = state.power ? 1 : 0;
	writeUint32(out + 3, state.unixTime);
	out[7] = state.hops;
	out[8] = static_cast<uint8_t>(state.clockMillis >> 8);
	out[9] = static_cast<uint8_t>(state.clockMillis);
	writeUint32(out + 10, state.timetableElapsedMs);
	writeUint32(out + 14, state.timetableFirst);
	writeUint32(out + 18, state.timetablePeriod);
}

bool decodeState(const uint8_t* payload, uint8_t length, ModuleSync::State& state) {
	if (length != ModuleSync::STATE_LENGTH) {
		return false;
	}
	state.mode = payload[0];
	state.brightness = payload[1];
	state.power = payload[2] != 0;
	state.unixTime = readUint32(payload + 3);
	state.hops = payload[7];
	state.clockMillis = (static_cast<uint16_t>(payload[8]) << 8) | payload[9];
	state.timetableElapsedMs = readUint32(payload + 10);
	state.timetableFirst = readUint32(payload + 14);
	state.timetablePeriod = readUint32(payload + 18);
	if (state.clockMillis >= 1000) {
		return false;
	}
	return true;
}

bool validName(const String& name) {
	if (name.length() == 0 || name.length() > ModuleMap::NAME_MAX_LENGTH) {
		return false;
	}
	for (unsigned int i = 0; i < name.length(); ++i) {
		const char c = name[i];
		const bool allowed = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
		if (!allowed) {
			return false;
		}
	}
	return true;
}

bool appendName(uint8_t* out, uint8_t& length, const String& name) {
	if (!validName(name)) {
		return false;
	}
	out[length++] = static_cast<uint8_t>(name.length());
	memcpy(out + length, name.c_str(), name.length());
	length += static_cast<uint8_t>(name.length());
	return true;
}

bool readName(const ModuleCodec::Message& message, uint8_t& offset, String& name) {
	if (offset >= message.length) {
		return false;
	}
	const uint8_t size = message.payload[offset];
	if (offset + 1 + size > message.length) {
		return false;
	}
	name = String();
	for (uint8_t i = 0; i < size; ++i) {
		name += static_cast<char>(message.payload[offset + 1 + i]);
	}
	if (!validName(name)) {
		return false;
	}
	offset += 1 + size;
	return true;
}

}  // namespace

namespace ModuleSync {

SyncParent::SyncParent(ModuleLink& transport) : transport(transport) {}

void SyncParent::setState(
    uint8_t mode, uint8_t brightness, bool power, uint32_t startMs, uint32_t timetableFirst, uint32_t timetablePeriod) {
	const State previous = current;
	const bool timerChanged = modeStartMs != startMs;
	current.mode = mode;
	current.brightness = brightness;
	current.power = power;
	current.timetableFirst = timetableFirst;
	current.timetablePeriod = timetablePeriod;
	modeStartMs = startMs;
	if (!current.sameDisplay(previous) || timerChanged || previous.timetableFirst != timetableFirst
	    || previous.timetablePeriod != timetablePeriod) {
		due = true;
	}
}

void SyncParent::update(uint32_t nowMs) {
	if (!due && nowMs - lastPublishMs < STATE_INTERVAL_MS) {
		return;
	}
	due = false;
	lastPublishMs = nowMs;
	timeval clock;
	gettimeofday(&clock, nullptr);
	current.unixTime = static_cast<uint32_t>(clock.tv_sec);
	current.clockMillis = static_cast<uint16_t>(clock.tv_usec / 1000);
	current.timetableElapsedMs = nowMs - modeStartMs;
	uint8_t payload[STATE_LENGTH];
	encodeState(current, payload);
	transport.send(TYPE_STATE, payload, STATE_LENGTH);
}

CommandSender::CommandSender(ModuleLink& transport)
    : transport(transport), senderId(static_cast<uint16_t>(esp_random())) {}

bool CommandSender::push(uint8_t command) {
	if (count == COMMAND_QUEUE_LENGTH) {
		return false;
	}
	pending[count++] = command;
	return true;
}

void CommandSender::update(uint32_t nowMs) {
	if (count == 0) {
		return;
	}
	if (!inFlight) {
		inFlight = true;
		inFlightSeq = nextSeq++;
	} else if (static_cast<int32_t>(nowMs - retryAtMs) < 0) {
		return;
	}
	const uint8_t payload[COMMAND_LENGTH] = {
		pending[0], inFlightSeq, static_cast<uint8_t>(senderId >> 8), static_cast<uint8_t>(senderId)
	};
	transport.send(TYPE_COMMAND, payload, COMMAND_LENGTH);
	// Random spread keeps two siblings that collided from colliding again.
	retryAtMs = nowMs + COMMAND_RETRY_MS + esp_random() % COMMAND_RETRY_JITTER_MS;
}

bool CommandSender::handleAck(const ModuleCodec::Message& message) {
	if (message.type != TYPE_ACK) {
		return false;
	}
	const bool mine = message.length == ACK_LENGTH && message.payload[0] == inFlightSeq
	                  && message.payload[1] == static_cast<uint8_t>(senderId >> 8)
	                  && message.payload[2] == static_cast<uint8_t>(senderId);
	if (inFlight && mine) {
		uint8_t done;
		take(done);
	}
	return true;
}

bool CommandSender::take(uint8_t& command) {
	if (count == 0) {
		return false;
	}
	command = pending[0];
	memmove(pending, pending + 1, count - 1);
	--count;
	inFlight = false;
	return true;
}

bool CommandReceiver::decode(const ModuleCodec::Message& message, Frame& frame) {
	if (message.type != TYPE_COMMAND || message.length != COMMAND_LENGTH) {
		return false;
	}
	frame.command = message.payload[0];
	frame.seq = message.payload[1];
	frame.senderId = static_cast<uint16_t>((message.payload[2] << 8) | message.payload[3]);
	return true;
}

bool CommandReceiver::duplicate(const Frame& frame) const {
	for (uint8_t i = 0; i < SENDERS; ++i) {
		if (used[i] && last[i].senderId == frame.senderId) {
			return last[i].seq == frame.seq;
		}
	}
	return false;
}

void CommandReceiver::remember(const Frame& frame) {
	for (uint8_t i = 0; i < SENDERS; ++i) {
		if (used[i] && last[i].senderId == frame.senderId) {
			last[i] = frame;
			return;
		}
	}
	used[victim] = true;
	last[victim] = frame;
	victim = (victim + 1) % SENDERS;
}

void CommandReceiver::acknowledge(ModuleLink& transport, const Frame& frame) {
	const uint8_t payload[ACK_LENGTH] = {
		frame.seq, static_cast<uint8_t>(frame.senderId >> 8), static_cast<uint8_t>(frame.senderId)
	};
	transport.send(TYPE_ACK, payload, ACK_LENGTH);
}

bool SyncChild::handle(const ModuleCodec::Message& message, uint32_t nowMs) {
	if (message.type != TYPE_STATE) {
		return false;
	}
	State incoming;
	if (decodeState(message.payload, message.length, incoming)) {
		incoming.receivedMs = nowMs;
		changed = changed || !stateSeen || !incoming.sameDisplay(remote);
		remote = incoming;
		stateSeen = true;
		lastStateMs = nowMs;
	}
	return true;
}

bool SyncChild::linked(uint32_t nowMs) {
	if (!stateSeen) {
		return false;
	}
	// Callers hold the link lock, so nowMs never precedes lastStateMs. The unsigned difference
	// wraps every 49.7 days, which is why the latch clears on the first expiry seen.
	if (nowMs - lastStateMs < LINK_TIMEOUT_MS + HOP_TIMEOUT_MS * remote.hops) {
		return true;
	}
	stateSeen = false;
	return false;
}

void SyncChild::relay(ModuleLink& transport, uint32_t nowMs) const {
	State next = remote;
	const uint32_t elapsedMs = nowMs - lastStateMs;
	const uint32_t clockMillis = next.clockMillis + elapsedMs;
	next.unixTime += clockMillis / 1000;
	next.clockMillis = clockMillis % 1000;
	next.timetableElapsedMs += elapsedMs;
	if (next.hops < 255) {
		++next.hops;
	}
	uint8_t payload[STATE_LENGTH];
	encodeState(next, payload);
	transport.send(TYPE_STATE, payload, STATE_LENGTH);
}

}  // namespace ModuleSync

namespace ModuleMap {

uint16_t mapKey(const String& city, const String& version) {
	uint32_t hash = 2166136261u;
	const String name = city + '/' + version;
	for (unsigned int i = 0; i < name.length(); ++i) {
		hash ^= static_cast<uint8_t>(name[i]);
		hash *= 16777619u;
	}
	return static_cast<uint16_t>(hash ^ (hash >> 16));
}

bool sendRequest(ModuleLink& transport, const String& city, const String& version, bool haveMap) {
	uint8_t payload[ModuleCodec::MAX_PAYLOAD];
	uint8_t length = 0;
	if (!appendName(payload, length, city) || !appendName(payload, length, version)) {
		return false;
	}
	payload[length++] = haveMap ? 1 : 0;
	return transport.send(TYPE_REQUEST, payload, length);
}

bool decodeRequest(const ModuleCodec::Message& message, String& city, String& version, bool& haveMap) {
	if (message.type != TYPE_REQUEST) {
		return false;
	}
	uint8_t offset = 0;
	if (!readName(message, offset, city) || !readName(message, offset, version) || offset + 1 != message.length) {
		return false;
	}
	haveMap = message.payload[offset] != 0;
	return true;
}

Sender::Sender(ModuleLink& transport) : transport(transport) {}

void Sender::load(String&& snapshot, uint16_t snapshotKey, uint8_t snapshotRevision) {
	json = std::move(snapshot);
	key = snapshotKey;
	revision = snapshotRevision;
	chunkCount = static_cast<uint16_t>((json.length() + CHUNK_DATA_LENGTH - 1) / CHUNK_DATA_LENGTH);
	nextIndex = 0;
	sending = chunkCount > 0;
}

void Sender::update(uint32_t nowMs) {
	if (!sending || nowMs - lastChunkMs < CHUNK_INTERVAL_MS) {
		return;
	}
	const size_t offset = static_cast<size_t>(nextIndex) * CHUNK_DATA_LENGTH;
	const size_t remaining = json.length() - offset;
	const uint8_t dataLength = remaining < CHUNK_DATA_LENGTH ? static_cast<uint8_t>(remaining) : CHUNK_DATA_LENGTH;

	uint8_t payload[ModuleCodec::MAX_PAYLOAD];
	payload[0] = revision;
	payload[1] = static_cast<uint8_t>(nextIndex >> 8);
	payload[2] = static_cast<uint8_t>(nextIndex);
	payload[3] = static_cast<uint8_t>(chunkCount >> 8);
	payload[4] = static_cast<uint8_t>(chunkCount);
	payload[5] = static_cast<uint8_t>(key >> 8);
	payload[6] = static_cast<uint8_t>(key);
	memcpy(payload + CHUNK_HEADER_LENGTH, json.c_str() + offset, dataLength);

	if (!transport.send(TYPE_MAP, payload, CHUNK_HEADER_LENGTH + dataLength)) {
		return;
	}
	lastChunkMs = nowMs;
	++nextIndex;
	if (nextIndex == chunkCount) {
		sending = false;
	}
}

Receiver::Receiver(uint16_t mapKeyValue) : key(mapKeyValue) {}

bool Receiver::handle(const ModuleCodec::Message& message) {
	if (message.type != TYPE_MAP) {
		return false;
	}
	if (message.length < CHUNK_HEADER_LENGTH) {
		return true;
	}

	const uint8_t* payload = message.payload;
	const uint8_t chunkRevision = payload[0];
	const uint16_t index = static_cast<uint16_t>((payload[1] << 8) | payload[2]);
	const uint16_t count = static_cast<uint16_t>((payload[3] << 8) | payload[4]);
	const uint16_t chunkKey = static_cast<uint16_t>((payload[5] << 8) | payload[6]);
	const uint8_t dataLength = message.length - CHUNK_HEADER_LENGTH;

	if (chunkKey != key || (applied && chunkRevision == appliedRevision)) {
		return true;
	}
	if (count == 0 || index >= count) {
		return true;
	}

	if (index == 0) {
		assembling = true;
		revision = chunkRevision;
		chunkCount = count;
		nextIndex = 0;
		buffer = String();
		buffer.reserve(static_cast<unsigned int>(count) * CHUNK_DATA_LENGTH);
	} else if (!assembling || chunkRevision != revision || index != nextIndex) {
		// A lost or out-of-order chunk spoils this transfer. The next repeat restarts it.
		assembling = false;
		return true;
	}

	for (uint8_t i = 0; i < dataLength; ++i) {
		buffer += static_cast<char>(payload[CHUNK_HEADER_LENGTH + i]);
	}
	++nextIndex;

	if (nextIndex == chunkCount) {
		assembling = false;
		complete = true;
		applied = true;
		appliedRevision = revision;
	}
	return true;
}

String Receiver::take() {
	String out = std::move(buffer);
	buffer = String();
	complete = false;
	return out;
}

void Receiver::reset() {
	buffer = String();
	assembling = false;
	complete = false;
	applied = false;
}

}  // namespace ModuleMap

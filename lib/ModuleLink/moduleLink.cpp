/**
 * @file moduleLink.cpp
 * @brief Implementation of the module link ports and framed link.
 */

#include "moduleLink.h"
#include <string.h>

namespace ModuleCodec {

uint16_t crc16(const uint8_t* data, size_t length) {
	uint16_t crc = 0xFFFF;
	for (size_t i = 0; i < length; ++i) {
		crc ^= static_cast<uint16_t>(data[i]) << 8;
		for (uint8_t bit = 0; bit < 8; ++bit) {
			crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x1021) : static_cast<uint16_t>(crc << 1);
		}
	}
	return crc;
}

size_t encode(uint8_t type, uint8_t seq, const uint8_t* payload, uint8_t length, uint8_t* out) {
	if (length > MAX_PAYLOAD) {
		return 0;
	}

	out[0] = SYNC;
	out[1] = type;
	out[2] = seq;
	out[3] = length;
	memcpy(&out[4], payload, length);

	const uint16_t crc = crc16(&out[1], 3 + static_cast<size_t>(length));
	out[4 + length] = static_cast<uint8_t>(crc >> 8);
	out[5 + length] = static_cast<uint8_t>(crc & 0xFF);
	return 6 + static_cast<size_t>(length);
}

void Decoder::push(uint8_t byte) {
	buffer[fill++] = byte;
}

void Decoder::consume(size_t count) {
	memmove(buffer, buffer + count, fill - count);
	fill -= count;
}

bool Decoder::next() {
	constexpr size_t HEADER_SIZE = 4;   // SYNC | TYPE | SEQ | LENGTH
	constexpr size_t TRAILER_SIZE = 2;  // CRC16

	while (fill > 0) {
		if (buffer[0] != SYNC) {
			consume(1);
			continue;
		}
		if (fill < HEADER_SIZE) {
			return false;
		}
		const uint8_t length = buffer[3];
		if (length > MAX_PAYLOAD) {
			++counters.badFrames;
			consume(1);
			continue;
		}
		const size_t total = HEADER_SIZE + length + TRAILER_SIZE;
		if (fill < total) {
			return false;
		}
		const uint16_t receivedCrc = static_cast<uint16_t>((buffer[total - 2] << 8) | buffer[total - 1]);
		if (crc16(&buffer[1], total - 3) != receivedCrc) {
			++counters.badFrames;
			consume(1);
			continue;
		}

		current.type = buffer[1];
		current.seq = buffer[2];
		current.length = length;
		memcpy(current.payload, &buffer[HEADER_SIZE], length);
		if (seqSeen) {
			counters.seqGaps += static_cast<uint8_t>(current.seq - expectedSeq);
		}
		seqSeen = true;
		expectedSeq = static_cast<uint8_t>(current.seq + 1);
		++counters.framesOk;
		consume(total);
		return true;
	}
	return false;
}

}  // namespace ModuleCodec

namespace {

// Holds a whole map chunk burst while the loop is busy parsing JSON.
constexpr size_t HW_RX_BUFFER_SIZE = 1024;
// Zero bytes sent ahead of each frame. The receiver switches pins on the first edge, and the decoder ignores these.
constexpr size_t WAKE_BYTES = 8;
constexpr uint8_t WAKE[WAKE_BYTES] = {};

}  // namespace

HardwareModulePort::HardwareModulePort(HardwareSerial& serialPort, int8_t rxPin, int8_t txPin, uint32_t baud)
    : serialPort(serialPort), rxPin(rxPin), txPin(txPin), baud(baud) {}

void HardwareModulePort::begin() {
	serialPort.setRxBufferSize(HW_RX_BUFFER_SIZE);
	serialPort.begin(baud, SERIAL_8N1, rxPin, txPin);
}

void HardwareModulePort::setRxPin(int8_t pin) {
	serialPort.setPins(pin, -1);
	rxPin = pin;
}

int HardwareModulePort::available() {
	return serialPort.available();
}

int HardwareModulePort::read() {
	return serialPort.read();
}

size_t HardwareModulePort::write(const uint8_t* data, size_t length) {
	return serialPort.write(data, length);
}

ModuleLink::ModuleLink(ModulePort& tx) : txPort(tx) {}

bool ModuleLink::send(uint8_t type, const uint8_t* payload, uint8_t length) {
	const size_t size = ModuleCodec::encode(type, txSeq, payload, length, txBuffer);
	if (size == 0) {
		return false;
	}
	++txSeq;
	txPort.write(WAKE, WAKE_BYTES);
	return txPort.write(txBuffer, size) == size;
}

ModuleInput::ModuleInput(ModulePort& rx, bool upstream) : rxPort(rx), isUpstream(upstream) {}

bool ModuleInput::poll() {
	for (;;) {
		if (decoder.next()) {
			return true;
		}
		if (rxPort.available() <= 0) {
			return false;
		}
		decoder.push(static_cast<uint8_t>(rxPort.read()));
	}
}

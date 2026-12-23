/**
 * @file moduleLink.h
 * @brief Frame codec, transport ports, and the framed message link between modular maps.
 *
 * Frame layout: SYNC | TYPE | SEQ | LENGTH | PAYLOAD[LENGTH] | CRC16 (big-endian).
 * The CRC covers TYPE through PAYLOAD. Frames carry no addresses and no
 * credentials; the receiver resynchronises on the next SYNC byte after any
 * bad frame.
 *
 * A map has one transmit stream, shared by all of its connectors, and one
 * ModuleInput per connector. Because the transmit stream numbers every frame,
 * each input sees a continuous sequence from its neighbour.
 */

#pragma once

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

namespace ModuleCodec {

constexpr uint8_t SYNC = 0xA5;
constexpr uint8_t MAX_PAYLOAD = 64;
constexpr size_t MAX_ENCODED_SIZE = 4 + MAX_PAYLOAD + 2;

/** @brief One decoded frame. */
struct Message {
	uint8_t type = 0;
	uint8_t seq = 0;
	uint8_t length = 0;
	uint8_t payload[MAX_PAYLOAD] = {};
};

/** @brief Receive counters for one link direction. */
struct Stats {
	uint32_t framesOk = 0;
	uint32_t badFrames = 0;
	/** Frames missing from the sequence, inferred from gaps in SEQ. */
	uint32_t seqGaps = 0;
};

/** @brief CRC-16/CCITT-FALSE (polynomial 0x1021, initial value 0xFFFF). */
uint16_t crc16(const uint8_t* data, size_t length);

/**
 * @brief Write one frame into out.
 * @param out Buffer of at least MAX_ENCODED_SIZE bytes.
 * @return Number of bytes written, or 0 when length exceeds MAX_PAYLOAD.
 */
size_t encode(uint8_t type, uint8_t seq, const uint8_t* payload, uint8_t length, uint8_t* out);

/**
 * @brief Buffering frame decoder.
 *
 * Bytes are held until a whole frame is present. A candidate that fails its
 * length or CRC check loses only its first byte, so a corrupt frame cannot
 * hide the valid frame behind it.
 */
class Decoder {
  public:
	/** @brief Append one received byte. Call next() before each push so the buffer never fills. */
	void push(uint8_t byte);

	/**
	 * @brief Extract the next complete, CRC-valid frame into message().
	 * @return True when a frame was extracted.
	 */
	bool next();

	/** @brief The most recently extracted frame. */
	const Message& message() const {
		return current;
	}

	const Stats& stats() const {
		return counters;
	}

  private:
	void consume(size_t count);

	uint8_t buffer[MAX_ENCODED_SIZE] = {};
	size_t fill = 0;
	Message current;
	Stats counters;
	uint8_t expectedSeq = 0;
	bool seqSeen = false;
};

}  // namespace ModuleCodec

/** @brief Byte stream used by a ModuleLink. */
class ModulePort {
  public:
	virtual ~ModulePort() {}

	virtual void begin() = 0;
	virtual int available() = 0;
	virtual int read() = 0;
	virtual size_t write(const uint8_t* data, size_t length) = 0;
};

/** @brief Port backed by one of the ESP32 hardware UARTs. A pin of -1 keeps the peripheral's default pin. */
class HardwareModulePort : public ModulePort {
  public:
	HardwareModulePort(HardwareSerial& serialPort, int8_t rxPin, int8_t txPin, uint32_t baud);

	void begin() override;
	int available() override;
	int read() override;
	size_t write(const uint8_t* data, size_t length) override;

	/** @brief Re-route the receive pin of a started port. Bytes already buffered are kept. */
	void setRxPin(int8_t pin);

  private:
	HardwareSerial& serialPort;
	int8_t rxPin;
	int8_t txPin;
	uint32_t baud;
};

/** @brief Transmit side of the link. Numbers each frame and writes it to the port. */
class ModuleLink {
  public:
	explicit ModuleLink(ModulePort& tx);

	/**
	 * @brief Frame and transmit one message.
	 * @return False when the payload is too long or the port did not accept the whole frame.
	 */
	bool send(uint8_t type, const uint8_t* payload, uint8_t length);

  private:
	ModulePort& txPort;
	uint8_t txSeq = 0;
	uint8_t txBuffer[ModuleCodec::MAX_ENCODED_SIZE] = {};
};

/** @brief Receive side of one connector, with its own frame decoder. */
class ModuleInput {
  public:
	/** @param upstream True when this connector faces the parent side of the tree. */
	ModuleInput(ModulePort& rx, bool upstream);

	/**
	 * @brief Consume available receive bytes.
	 * @return True when a complete valid frame arrived; read it with message().
	 *         Call again to drain further frames already in the buffer.
	 */
	bool poll();

	bool upstream() const {
		return isUpstream;
	}
	const ModuleCodec::Message& message() const {
		return decoder.message();
	}
	const ModuleCodec::Stats& stats() const {
		return decoder.stats();
	}

  private:
	ModulePort& rxPort;
	bool isUpstream;
	ModuleCodec::Decoder decoder;
};

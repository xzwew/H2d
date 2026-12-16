/**
 * H2D archive container.
 *
 * The payload is a normal ZIP archive, but every payload byte is XOR-obfuscated
 * and prefixed with a small header. Regular archive tools therefore don't open
 * the file directly, while the LOVE fork can decode it in memory and mount the
 * resulting ZIP through PhysFS.
 *
 * Layout:
 *   header(24) + obfuscated ZIP payload + trailer(16)
 *
 * The trailer makes it possible to find an archive appended to an executable
 * without scanning the whole file.
 */
#ifndef LOVE_H2D_ARCHIVE_H
#define LOVE_H2D_ARCHIVE_H

#include "int.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace love
{
namespace h2darchive
{

// "H2DARC01"
static const uint8 MAGIC[8] = {'H', '2', 'D', 'A', 'R', 'C', '0', '1'};
// "H2DEND01"
static const uint8 TRAILER_MAGIC[8] = {'H', '2', 'D', 'E', 'N', 'D', '0', '1'};

static const size_t HEADER_SIZE = 24;  // magic(8) + payload size(8) + key(4) + flags(4)
static const size_t TRAILER_SIZE = 16; // magic(8) + total container size(8)
static const size_t SEARCH_WINDOW = 1024 * 1024; // Fallback scan for appended archives.

inline void putLE32(uint8 *dst, uint32 v)
{
	dst[0] = (uint8) (v & 0xFF);
	dst[1] = (uint8) ((v >> 8) & 0xFF);
	dst[2] = (uint8) ((v >> 16) & 0xFF);
	dst[3] = (uint8) ((v >> 24) & 0xFF);
}

inline void putLE64(uint8 *dst, uint64 v)
{
	for (int i = 0; i < 8; i++)
		dst[i] = (uint8) ((v >> (i * 8)) & 0xFF);
}

inline uint32 getLE32(const uint8 *src)
{
	return (uint32) src[0]
		| ((uint32) src[1] << 8)
		| ((uint32) src[2] << 16)
		| ((uint32) src[3] << 24);
}

inline uint64 getLE64(const uint8 *src)
{
	uint64 v = 0;
	for (int i = 0; i < 8; i++)
		v |= ((uint64) src[i]) << (i * 8);
	return v;
}

inline uint8 keystream(uint32 key, uint64 i)
{
	uint32 x = key ^ (uint32) (i * 2654435761u);
	x ^= x >> 16;
	x *= 0x45d9f3bu;
	x ^= x >> 16;
	return (uint8) (x & 0xFF);
}

inline bool hasMagic(const uint8 *data, size_t size)
{
	return data != nullptr && size >= sizeof(MAGIC)
		&& std::memcmp(data, MAGIC, sizeof(MAGIC)) == 0;
}

inline bool readHeader(const uint8 *in, size_t inSize, uint64 &payloadSize, uint32 &key, uint32 &flags)
{
	if (!hasMagic(in, inSize) || inSize < HEADER_SIZE)
		return false;

	payloadSize = getLE64(in + 8);
	key = getLE32(in + 16);
	flags = getLE32(in + 20);

	return payloadSize <= (uint64) (inSize - HEADER_SIZE)
		&& payloadSize <= (uint64) std::numeric_limits<size_t>::max();
}

inline bool readTrailer(const uint8 *trailer, size_t size, uint64 &containerSize)
{
	if (trailer == nullptr || size < TRAILER_SIZE)
		return false;
	if (std::memcmp(trailer, TRAILER_MAGIC, sizeof(TRAILER_MAGIC)) != 0)
		return false;

	containerSize = getLE64(trailer + 8);
	return containerSize >= HEADER_SIZE + TRAILER_SIZE;
}

inline bool decodePayload(const uint8 *payload, uint64 payloadSize, uint32 key, std::vector<uint8> &outZip)
{
	if (payloadSize > (uint64) std::numeric_limits<size_t>::max())
		return false;
	if (payloadSize > 0 && payload == nullptr)
		return false;

	outZip.resize((size_t) payloadSize);
	for (uint64 i = 0; i < payloadSize; i++)
		outZip[(size_t) i] = payload[(size_t) i] ^ keystream(key, i);

	return true;
}

inline bool decode(const uint8 *in, size_t inSize, std::vector<uint8> &outZip)
{
	uint64 payloadSize = 0;
	uint32 key = 0;
	uint32 flags = 0;
	if (!readHeader(in, inSize, payloadSize, key, flags))
		return false;
	(void) flags;

	return decodePayload(in + HEADER_SIZE, payloadSize, key, outZip);
}

inline std::vector<uint8> encode(const uint8 *zipData, size_t zipSize, uint32 key)
{
	std::vector<uint8> out(HEADER_SIZE + zipSize + TRAILER_SIZE);

	std::memcpy(&out[0], MAGIC, sizeof(MAGIC));
	putLE64(&out[8], (uint64) zipSize);
	putLE32(&out[16], key);
	putLE32(&out[20], 0);

	for (uint64 i = 0; i < (uint64) zipSize; i++)
		out[HEADER_SIZE + (size_t) i] = zipData[(size_t) i] ^ keystream(key, i);

	std::memcpy(&out[HEADER_SIZE + zipSize], TRAILER_MAGIC, sizeof(TRAILER_MAGIC));
	putLE64(&out[HEADER_SIZE + zipSize + 8], (uint64) out.size());

	return out;
}

} // h2darchive
} // love

#endif // LOVE_H2D_ARCHIVE_H

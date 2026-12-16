/**
 * Copyright (c) 2006-2026 LOVE Development Team
 *
 * This software is provided 'as-is', without any express or implied
 * warranty.  In no event will the authors be held liable for any damages
 * arising from the use of this software.
 */

#include "config.h"
#include "h2dpack.h"
#include "h2darchive.h"

extern "C"
{
	#include <lua.h>
	#include <lauxlib.h>
}

// The CLI packer is only built for desktop targets with std::filesystem and
// the linked Lua/LuaJIT runtime. Other platforms get a stub below.
#if (defined(LOVE_WINDOWS) || defined(LOVE_LINUX)) && !defined(LOVE_ANDROID)

#include "common/utf8.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <random>
#include <vector>

namespace fs = std::filesystem;

namespace love
{
namespace h2dpack
{

// LuaJIT bytecode is architecture-specific. The original source is also stored
// under this prefix so another architecture can compile it at load time.
static const char SOURCE_PREFIX[] = ".h2dsrc/";

static fs::path toPath(const std::string &str)
{
#ifdef LOVE_WINDOWS
	return fs::path(love::to_widestr(str));
#else
	return fs::path(str);
#endif
}

static void putLE16(std::vector<uint8> &out, uint16 v)
{
	out.push_back((uint8) (v & 0xFF));
	out.push_back((uint8) ((v >> 8) & 0xFF));
}

static void putLE32(std::vector<uint8> &out, uint32 v)
{
	for (int i = 0; i < 4; i++)
		out.push_back((uint8) ((v >> (i * 8)) & 0xFF));
}

static uint32 crc32(const uint8 *data, size_t size)
{
	static uint32 table[256];
	static bool initialized = false;

	if (!initialized)
	{
		for (uint32 i = 0; i < 256; i++)
		{
			uint32 c = i;
			for (int j = 0; j < 8; j++)
				c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
			table[i] = c;
		}
		initialized = true;
	}

	uint32 crc = 0xFFFFFFFFu;
	for (size_t i = 0; i < size; i++)
		crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
	return crc ^ 0xFFFFFFFFu;
}

static uint16 zipNameFlags(const std::string &name)
{
	for (size_t i = 0; i < name.size(); i++)
	{
		if ((unsigned char) name[i] >= 0x80)
			return 0x0800; // UTF-8 filename bit.
	}
	return 0;
}

struct ZipEntry
{
	std::string name;
	std::vector<uint8> data;
	uint32 crc = 0;
	uint32 offset = 0;
};

static bool buildZip(std::vector<ZipEntry> &entries, std::vector<uint8> &out)
{
	if (entries.size() > 0xFFFF)
		return false;

	out.clear();

	for (ZipEntry &entry : entries)
	{
		if (out.size() > 0xFFFFFFFFu - (32u + entry.name.size() + entry.data.size()))
			return false;

		if (entry.name.size() > 0xFFFF || entry.data.size() > 0xFFFFFFFFu)
			return false;

		uint32 offset = (uint32) out.size();
		uint16 flags = zipNameFlags(entry.name);
		uint32 size = (uint32) entry.data.size();

		// Local file header.
		putLE32(out, 0x04034B50);
		putLE16(out, 20);      // Version needed.
		putLE16(out, flags);
		putLE16(out, 0);       // Stored, no compression.
		putLE16(out, 0x0000);  // DOS time.
		putLE16(out, 0x0021);  // DOS date: 1980-01-01.
		putLE32(out, entry.crc);
		putLE32(out, size);
		putLE32(out, size);
		putLE16(out, (uint16) entry.name.size());
		putLE16(out, 0);       // Extra field length.
		out.insert(out.end(), entry.name.begin(), entry.name.end());
		out.insert(out.end(), entry.data.begin(), entry.data.end());

		// The central directory stores the absolute offset itself.
		entry.offset = offset;
	}

	uint32 centralOffset = (uint32) out.size();
	uint32 centralSize = 0;

	for (const ZipEntry &entry : entries)
	{
		uint16 flags = zipNameFlags(entry.name);
		uint32 size = (uint32) entry.data.size();

		// Central directory file header.
		putLE32(out, 0x02014B50);
		putLE16(out, 20);      // Version made by.
		putLE16(out, 20);      // Version needed.
		putLE16(out, flags);
		putLE16(out, 0);       // Stored.
		putLE16(out, 0x0000);
		putLE16(out, 0x0021);
		putLE32(out, entry.crc);
		putLE32(out, size);
		putLE32(out, size);
		putLE16(out, (uint16) entry.name.size());
		putLE16(out, 0);       // Extra length.
		putLE16(out, 0);       // Comment length.
		putLE16(out, 0);       // Disk number start.
		putLE16(out, 0);       // Internal attributes.
		putLE32(out, 0);       // External attributes.
		putLE32(out, entry.offset);
		out.insert(out.end(), entry.name.begin(), entry.name.end());

		centralSize += (uint32) (46 + entry.name.size());
	}

	if (out.size() > 0xFFFFFFFFu - 22u)
		return false;

	// End of central directory record.
	putLE32(out, 0x06054B50);
	putLE16(out, 0);
	putLE16(out, 0);
	putLE16(out, (uint16) entries.size());
	putLE16(out, (uint16) entries.size());
	putLE32(out, centralSize);
	putLE32(out, centralOffset);
	putLE16(out, 0);

	return true;
}

static bool readFileBytes(const fs::path &path, std::vector<uint8> &out)
{
	std::ifstream in(path, std::ios::binary);
	if (!in)
		return false;

	in.seekg(0, std::ios::end);
	std::streamoff size = in.tellg();
	if (size < 0)
		return false;
	in.seekg(0, std::ios::beg);

	out.resize((size_t) size);
	if (size == 0)
		return true;

	in.read((char *) out.data(), size);
	return in.good() || in.eof();
}

static int dumpWriter(lua_State *, const void *data, size_t size, void *userdata)
{
	std::vector<uint8> *out = (std::vector<uint8> *) userdata;
	const uint8 *bytes = (const uint8 *) data;
	out->insert(out->end(), bytes, bytes + size);
	return 0;
}

static bool compileLuaBytes(const std::vector<uint8> &source, const std::string &name,
                            std::vector<uint8> &out, std::string &error)
{
	lua_State *L = luaL_newstate();
	if (!L)
	{
		error = "Out of memory while creating Lua state.";
		return false;
	}

	const char *buffer = source.empty() ? "" : (const char *) source.data();
	std::string chunkname = "@" + name;

	int status = luaL_loadbuffer(L, buffer, source.size(), chunkname.c_str());
	if (status != 0)
	{
		const char *msg = lua_tostring(L, -1);
		error = name + ": " + (msg ? msg : "Lua compilation failed.");
		lua_close(L);
		return false;
	}

	out.clear();
	status = lua_dump(L, dumpWriter, &out);
	if (status != 0)
	{
		error = name + ": Failed to dump LuaJIT bytecode.";
		lua_close(L);
		return false;
	}

	lua_close(L);
	return true;
}

static bool makeArchiveName(const fs::path &root, const fs::path &file, std::string &name)
{
	fs::path rel = fs::relative(file, root);
	if (rel.empty())
		return false;

	for (const fs::path &part : rel)
	{
		std::string p = part.u8string();
		if (p == ".." || p == ".")
			return false;
	}

	name = rel.u8string();
	std::replace(name.begin(), name.end(), '\\', '/');
	while (!name.empty() && name[0] == '/')
		name.erase(name.begin());

	return !name.empty();
}

bool packDirectory(const std::string &inputDir, const std::string &outputFile, std::string &error)
{
	error.clear();

	fs::path root = toPath(inputDir);
	fs::path outPath = toPath(outputFile);

	std::error_code ec;
	if (!fs::is_directory(root, ec))
	{
		error = "Input path is not a directory: " + inputDir;
		return false;
	}

	fs::path absOutput = fs::absolute(outPath, ec);
	if (ec)
		absOutput.clear();
	ec.clear();

	std::vector<ZipEntry> entries;

	for (fs::recursive_directory_iterator it(root, ec), end; it != end; it.increment(ec))
	{
		if (ec)
		{
			error = ec.message();
			return false;
		}

		if (!it->is_regular_file(ec))
		{
			ec.clear();
			continue;
		}
		ec.clear();

		if (!absOutput.empty())
		{
			std::error_code absEc;
			fs::path absEntry = fs::absolute(it->path(), absEc);
			if (!absEc && absEntry == absOutput)
				continue;
		}

		std::string name;
		if (!makeArchiveName(root, it->path(), name))
			continue;

		ZipEntry entry;
		entry.name = name;

		std::vector<uint8> source;
		if (!readFileBytes(it->path(), source))
		{
			error = "Could not read file: " + name;
			return false;
		}

		std::string ext = it->path().extension().u8string();
		std::transform(ext.begin(), ext.end(), ext.begin(),
			[](unsigned char c) { return (char) std::tolower(c); });

		if (ext == ".lua")
		{
			ZipEntry sourceEntry;
			sourceEntry.name = std::string(SOURCE_PREFIX) + name;
			sourceEntry.data = source;
			sourceEntry.crc = crc32(sourceEntry.data.data(), sourceEntry.data.size());
			entries.push_back(std::move(sourceEntry));

			if (!compileLuaBytes(source, name, entry.data, error))
				return false;
		}
		else
			entry.data = std::move(source);

		entry.crc = crc32(entry.data.data(), entry.data.size());
		entries.push_back(std::move(entry));
	}

	std::sort(entries.begin(), entries.end(),
		[](const ZipEntry &a, const ZipEntry &b) { return a.name < b.name; });

	std::vector<uint8> zip;
	if (!buildZip(entries, zip))
	{
		error = "Archive is too large (ZIP64 is not supported).";
		return false;
	}

	std::random_device rd;
	uint32 key = ((uint32) rd() << 16) ^ (uint32) rd();
	std::vector<uint8> archive = h2darchive::encode(zip.data(), zip.size(), key);

	fs::path parent = outPath.parent_path();
	if (!parent.empty())
	{
		fs::create_directories(parent, ec);
		if (ec)
		{
			error = "Could not create output directory: " + ec.message();
			return false;
		}
	}

	std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
	if (!out)
	{
		error = "Could not open output file: " + outputFile;
		return false;
	}

	out.write((const char *) archive.data(), (std::streamsize) archive.size());
	if (!out)
	{
		error = "Could not write output file: " + outputFile;
		return false;
	}

	return true;
}

} // h2dpack
} // love

#else // desktop packer unavailable

namespace love
{
namespace h2dpack
{

bool packDirectory(const std::string &, const std::string &, std::string &error)
{
	error = "Packaging is only supported on Windows and Linux desktop builds.";
	return false;
}

} // h2dpack
} // love

#endif

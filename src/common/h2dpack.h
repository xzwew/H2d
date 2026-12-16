#pragma once

#include <string>

namespace love
{
namespace h2dpack
{

/**
 * Compile all .lua files in inputDir with the linked Lua/LuaJIT runtime, put
 * every file into an obfuscated H2D archive and write it to outputFile.
 */
bool packDirectory(const std::string &inputDir, const std::string &outputFile, std::string &error);

} // h2dpack
} // love

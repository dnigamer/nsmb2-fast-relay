// Command-line option parsing for the fast-relay server binary.
#pragma once

#include "room_server.hpp"

#include <string>

namespace fastrelay {

struct CliOptions {
    ServerConfig config;
    std::string password_file;
    bool help = false;
    bool version = false;
};

// Parses argv[1..argc). Returns false and sets *error on invalid input.
bool ParseOptions(int argc, char** argv, CliOptions* out, std::string* error);

// Reads the room password from a file (one trailing CR/LF stripped, max 4096 bytes).
bool ReadPasswordFile(const std::string& path, std::string* password, std::string* error);

// Returns the help/usage text listing all supported options.
std::string Usage();

// Returns the version banner (for example "fast-relay 0.1.0").
std::string Version();

} // namespace fastrelay

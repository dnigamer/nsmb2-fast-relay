#include "options.hpp"

#include <string>
#include <utility>

namespace fastrelay {

namespace {

void SetError(std::string* error, const std::string& message) {
    if (error != nullptr) {
        *error = message;
    }
}

// Parses a non-empty decimal string in [0, max] without signs or whitespace.
bool ParseNumber(const std::string& text, unsigned long max, unsigned long* out) {
    if (text.empty()) {
        return false;
    }
    unsigned long value = 0;
    for (char ch : text) {
        if (ch < '0' || ch > '9') {
            return false;
        }
        value = value * 10 + static_cast<unsigned long>(ch - '0');
        if (value > max) {
            return false;
        }
    }
    *out = value;
    return true;
}

} // namespace

bool ParseOptions(int argc, char** argv, CliOptions* out, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (out == nullptr) {
        SetError(error, "internal error: missing options output");
        return false;
    }

    CliOptions parsed;
    for (int i = 1; i < argc; ++i) {
        if (argv == nullptr || argv[i] == nullptr) {
            SetError(error, "invalid argument list");
            return false;
        }
        const std::string arg = argv[i];
        auto take_value = [&](std::string* value) -> bool {
            if (i + 1 >= argc || argv[i + 1] == nullptr) {
                SetError(error, "missing value for " + arg);
                return false;
            }
            ++i;
            *value = argv[i];
            return true;
        };

        if (arg == "--bind") {
            if (!take_value(&parsed.config.bind_address)) {
                return false;
            }
        } else if (arg == "--port") {
            std::string value;
            if (!take_value(&value)) {
                return false;
            }
            unsigned long number = 0;
            if (!ParseNumber(value, 65535, &number) || number < 1) {
                SetError(error, "invalid value for --port: '" + value +
                                    "' (expected 1..65535)");
                return false;
            }
            parsed.config.port = static_cast<u16>(number);
        } else if (arg == "--password") {
            if (!take_value(&parsed.config.password)) {
                return false;
            }
        } else if (arg == "--name") {
            if (!take_value(&parsed.config.room_name)) {
                return false;
            }
        } else if (arg == "--slots") {
            std::string value;
            if (!take_value(&value)) {
                return false;
            }
            unsigned long number = 0;
            if (!ParseNumber(value, 16, &number) || number < 2) {
                SetError(error, "invalid value for --slots: '" + value +
                                    "' (expected 2..16)");
                return false;
            }
            parsed.config.max_members = static_cast<u32>(number);
        } else if (arg == "--reliable-data") {
            parsed.config.reliable_data = true;
        } else if (arg == "--verbose") {
            parsed.config.verbose = true;
        } else if (arg == "--help") {
            parsed.help = true;
        } else if (arg == "--version") {
            parsed.version = true;
        } else if (arg.rfind("--", 0) == 0) {
            SetError(error, "unknown option: " + arg);
            return false;
        } else {
            SetError(error, "unexpected argument: " + arg);
            return false;
        }
    }

    *out = std::move(parsed);
    return true;
}

std::string Usage() {
    return "Usage: fast-relay [options]\n"
           "\n"
           "Minimal Azahar-compatible room relay for NSMB2. Game broadcast frames\n"
           "(beacons and SecureData) are forwarded as unreliable UDP; other room\n"
           "traffic stays reliable.\n"
           "\n"
           "Options:\n"
           "  --bind ADDR        UDP address to listen on (default: 0.0.0.0)\n"
           "  --port N           UDP port, 1..65535 (default: 24872)\n"
           "  --password STR     Room password (default: none)\n"
           "  --name STR         Room name (default: NSMB2 Fast Relay)\n"
           "  --slots N          Maximum members, 2..16 (default: 8)\n"
           "  --reliable-data    Forward game data reliably (A/B baseline)\n"
           "  --verbose          Log connection, join and leave events, and stats every 10 s\n"
           "  --help             Show this help and exit\n"
           "  --version          Show version and exit\n";
}

std::string Version() {
    return "fast-relay 0.1.0";
}

} // namespace fastrelay

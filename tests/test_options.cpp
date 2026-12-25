#include "options.hpp"
#include "test_util.hpp"

#include <string>
#include <vector>

namespace {

using fastrelay::CliOptions;
using fastrelay::ParseOptions;
using fastrelay::u32;
using fastrelay::Usage;

bool Parse(const std::vector<std::string>& args, CliOptions* out, std::string* error) {
    std::vector<std::string> storage;
    storage.reserve(args.size() + 1);
    storage.push_back("fast-relay");
    storage.insert(storage.end(), args.begin(), args.end());
    std::vector<char*> argv;
    argv.reserve(storage.size() + 1);
    for (std::string& arg : storage) {
        argv.push_back(arg.data());
    }
    argv.push_back(nullptr);
    error->clear();
    return ParseOptions(static_cast<int>(storage.size()), argv.data(), out, error);
}

void TestDefaults() {
    CliOptions options;
    options.help = true; // ParseOptions must overwrite with fresh defaults.
    options.config.port = 1;
    std::string error = "stale";
    CHECK(Parse({}, &options, &error));
    CHECK(error.empty());
    CHECK_EQ(options.config.bind_address, std::string("0.0.0.0"));
    CHECK_EQ(options.config.port, fastrelay::u16(24872));
    CHECK_EQ(options.config.room_name, std::string("NSMB2 Fast Relay"));
    CHECK_EQ(options.config.password, std::string(""));
    CHECK_EQ(options.config.max_members, u32(8));
    CHECK(!options.config.reliable_data);
    CHECK(!options.config.verbose);
    CHECK(!options.help);
    CHECK(!options.version);
}

void TestBindOption() {
    CliOptions options;
    std::string error;
    CHECK(Parse({"--bind", "127.0.0.1"}, &options, &error));
    CHECK(error.empty());
    CHECK_EQ(options.config.bind_address, std::string("127.0.0.1"));
    CHECK_EQ(options.config.port, fastrelay::u16(24872));
}

void TestPortOption() {
    CliOptions options;
    std::string error;
    CHECK(Parse({"--port", "12345"}, &options, &error));
    CHECK(error.empty());
    CHECK_EQ(options.config.port, fastrelay::u16(12345));

    CHECK(Parse({"--port", "1"}, &options, &error));
    CHECK_EQ(options.config.port, fastrelay::u16(1));

    CHECK(Parse({"--port", "65535"}, &options, &error));
    CHECK_EQ(options.config.port, fastrelay::u16(65535));
}

void TestPasswordOption() {
    CliOptions options;
    std::string error;
    CHECK(Parse({"--password", "s3cret pass"}, &options, &error));
    CHECK(error.empty());
    CHECK_EQ(options.config.password, std::string("s3cret pass"));

    CHECK(Parse({"--password", ""}, &options, &error));
    CHECK(error.empty());
    CHECK_EQ(options.config.password, std::string(""));
}

void TestNameOption() {
    CliOptions options;
    std::string error;
    CHECK(Parse({"--name", "My Room"}, &options, &error));
    CHECK(error.empty());
    CHECK_EQ(options.config.room_name, std::string("My Room"));
}

void TestSlotsOption() {
    CliOptions options;
    std::string error;
    CHECK(Parse({"--slots", "4"}, &options, &error));
    CHECK(error.empty());
    CHECK_EQ(options.config.max_members, u32(4));

    CHECK(Parse({"--slots", "2"}, &options, &error));
    CHECK_EQ(options.config.max_members, u32(2));

    CHECK(Parse({"--slots", "16"}, &options, &error));
    CHECK_EQ(options.config.max_members, u32(16));
}

void TestCombinedOptions() {
    CliOptions options;
    std::string error;
    CHECK(Parse({"--bind", "0.0.0.0", "--port", "24872", "--password", "pw",
                 "--name", "NSMB2", "--slots", "2"},
                &options, &error));
    CHECK(error.empty());
    CHECK_EQ(options.config.bind_address, std::string("0.0.0.0"));
    CHECK_EQ(options.config.port, fastrelay::u16(24872));
    CHECK_EQ(options.config.password, std::string("pw"));
    CHECK_EQ(options.config.room_name, std::string("NSMB2"));
    CHECK_EQ(options.config.max_members, u32(2));
    CHECK(!options.config.reliable_data);
    CHECK(!options.config.verbose);
}

void TestBooleanOptions() {
    CliOptions options;
    std::string error;
    CHECK(Parse({"--reliable-data"}, &options, &error));
    CHECK(error.empty());
    CHECK(options.config.reliable_data);
    CHECK(!options.config.verbose);

    CHECK(Parse({"--verbose"}, &options, &error));
    CHECK(error.empty());
    CHECK(!options.config.reliable_data);
    CHECK(options.config.verbose);

    CHECK(Parse({"--reliable-data", "--verbose"}, &options, &error));
    CHECK(error.empty());
    CHECK(options.config.reliable_data);
    CHECK(options.config.verbose);
}

void TestHelpAndVersion() {
    CliOptions options;
    std::string error;
    CHECK(Parse({"--help"}, &options, &error));
    CHECK(error.empty());
    CHECK(options.help);
    CHECK(!options.version);

    CHECK(Parse({"--version"}, &options, &error));
    CHECK(error.empty());
    CHECK(!options.help);
    CHECK(options.version);

    CHECK(Parse({"--help", "--version"}, &options, &error));
    CHECK(error.empty());
    CHECK(options.help);
    CHECK(options.version);
}

void TestInvalidPort() {
    const char* values[] = {"0", "65536", "abc", "-1", "+80", " 80", "80 ",
                            "123abc", "", "999999999999999999999"};
    for (const char* value : values) {
        CliOptions options;
        std::string error;
        CHECK(!Parse({"--port", value}, &options, &error));
        CHECK(!error.empty());
        CHECK(error.find("--port") != std::string::npos);
    }
}

void TestInvalidSlots() {
    const char* values[] = {"0", "1", "17", "abc", "-1", "+4", "2x", "",
                            "999999999999999999999"};
    for (const char* value : values) {
        CliOptions options;
        std::string error;
        CHECK(!Parse({"--slots", value}, &options, &error));
        CHECK(!error.empty());
        CHECK(error.find("--slots") != std::string::npos);
    }
}

void TestMissingValues() {
    const char* options_with_values[] = {"--bind", "--port", "--password", "--name", "--slots"};
    for (const char* option : options_with_values) {
        CliOptions options;
        std::string error;
        CHECK(!Parse({option}, &options, &error));
        CHECK(!error.empty());
        CHECK(error.find(option) != std::string::npos);
    }
}

void TestUnknownOptions() {
    const std::vector<std::vector<std::string>> cases = {
        {"--unknown"},
        {"-h"},
        {"extra"},
        {"--port", "24872", "--bogus"},
    };
    for (const auto& args : cases) {
        CliOptions options;
        std::string error;
        CHECK(!Parse(args, &options, &error));
        CHECK(!error.empty());
    }

    CliOptions options;
    std::string error;
    CHECK(!Parse({"--port", "24872", "--bogus"}, &options, &error));
    CHECK(error.find("--bogus") != std::string::npos);
}

void TestUsage() {
    const std::string usage = Usage();
    CHECK(usage.find("Usage") != std::string::npos);
    const char* required[] = {"--bind",   "--port", "--password", "--name", "--slots",
                              "--reliable-data", "--verbose", "--help", "--version"};
    for (const char* token : required) {
        CHECK(usage.find(token) != std::string::npos);
    }
    CHECK(usage.find("24872") != std::string::npos);
    CHECK(usage.find("0.0.0.0") != std::string::npos);
    CHECK(usage.find("NSMB2 Fast Relay") != std::string::npos);

    const std::string version = fastrelay::Version();
    CHECK(version.find("fast-relay") != std::string::npos);
    CHECK(version.find("0.1.0") != std::string::npos);
}

} // namespace

int main() {
    TestDefaults();
    TestBindOption();
    TestPortOption();
    TestPasswordOption();
    TestNameOption();
    TestSlotsOption();
    TestCombinedOptions();
    TestBooleanOptions();
    TestHelpAndVersion();
    TestInvalidPort();
    TestInvalidSlots();
    TestMissingValues();
    TestUnknownOptions();
    TestUsage();
    return testutil::Finish();
}

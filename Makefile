CXX ?= g++
CC ?= gcc

BUILD := build
ENET_DIR := third_party/enet

HARDEN_CFLAGS ?= -fstack-protector-strong -fstack-clash-protection -D_FORTIFY_SOURCE=2 -fPIE
HARDEN_LDFLAGS ?= -pie -Wl,-z,relro,-z,now -Wl,-z,noexecstack

CXXFLAGS ?= -std=c++17 -O2 -g -Wall -Wextra -Werror
CXXFLAGS += $(HARDEN_CFLAGS) -Isrc -Ithird_party/enet/include -pthread -MMD -MP

ENET_CFLAGS := -O2 -g $(HARDEN_CFLAGS) -I$(ENET_DIR)/include \
	-DHAS_FCNTL=1 -DHAS_POLL=1 -DHAS_SOCKLEN_T=1 \
	-DHAS_GETADDRINFO=1 -DHAS_GETNAMEINFO=1 \
	-DHAS_INET_PTON=1 -DHAS_INET_NTOP=1 -DHAS_MSGHDR_FLAGS=1 -w

ENET_SRCS := callbacks compress host list packet peer protocol unix
ENET_OBJS := $(addprefix $(BUILD)/enet/,$(addsuffix .o,$(ENET_SRCS)))

PROTOCOL_OBJS := $(BUILD)/src/room_protocol.o
SERVER_OBJS := $(BUILD)/src/room_server.o
SERVER_TEST_OBJS := $(BUILD)/src/room_server_test.o
OPTIONS_OBJS := $(BUILD)/src/options.o

.PHONY: all test clean

all: $(BUILD)/fast-relay $(BUILD)/test_protocol $(BUILD)/test_server $(BUILD)/test_options

$(BUILD) $(BUILD)/src $(BUILD)/enet:
	mkdir -p $@

$(BUILD)/enet/%.o: $(ENET_DIR)/src/%.c | $(BUILD)/enet
	$(CC) $(ENET_CFLAGS) -c $< -o $@

$(BUILD)/src/%.o: src/%.cpp | $(BUILD)/src
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD)/src/room_server_test.o: src/room_server.cpp src/room_server.hpp | $(BUILD)/src
	$(CXX) $(CXXFLAGS) -DFASTRELAY_TESTING -c src/room_server.cpp -o $@

$(BUILD)/test_protocol: tests/test_protocol.cpp tests/test_util.hpp $(PROTOCOL_OBJS) | $(BUILD)
	$(CXX) $(CXXFLAGS) tests/test_protocol.cpp $(PROTOCOL_OBJS) $(HARDEN_LDFLAGS) -o $@

$(BUILD)/test_server: tests/test_server.cpp tests/test_client.hpp tests/test_util.hpp \
		src/room_server.hpp src/room_protocol.hpp $(PROTOCOL_OBJS) $(SERVER_TEST_OBJS) $(ENET_OBJS) | $(BUILD)
	$(CXX) $(CXXFLAGS) -DFASTRELAY_TESTING tests/test_server.cpp $(PROTOCOL_OBJS) $(SERVER_TEST_OBJS) $(ENET_OBJS) $(HARDEN_LDFLAGS) -o $@

$(BUILD)/test_options: tests/test_options.cpp tests/test_util.hpp src/options.hpp \
		src/room_server.hpp $(OPTIONS_OBJS) | $(BUILD)
	$(CXX) $(CXXFLAGS) tests/test_options.cpp $(OPTIONS_OBJS) $(HARDEN_LDFLAGS) -o $@

$(BUILD)/fast-relay: src/main.cpp src/options.hpp src/room_server.hpp src/room_protocol.hpp \
		$(OPTIONS_OBJS) $(SERVER_OBJS) $(PROTOCOL_OBJS) $(ENET_OBJS) | $(BUILD)
	$(CXX) $(CXXFLAGS) src/main.cpp $(OPTIONS_OBJS) $(SERVER_OBJS) $(PROTOCOL_OBJS) $(ENET_OBJS) $(HARDEN_LDFLAGS) -o $@

test: $(BUILD)/test_protocol $(BUILD)/test_server $(BUILD)/test_options
	./$(BUILD)/test_protocol
	./$(BUILD)/test_server
	./$(BUILD)/test_options

clean:
	rm -rf $(BUILD)

-include $(wildcard $(BUILD)/src/*.d)

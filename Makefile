CXX ?= g++
CC ?= gcc

BUILD := build
ENET_DIR := third_party/enet

CXXFLAGS ?= -std=c++17 -O2 -g -Wall -Wextra -Werror
CXXFLAGS += -Isrc -Ithird_party/enet/include -pthread -MMD -MP

ENET_CFLAGS := -O2 -g -I$(ENET_DIR)/include \
	-DHAS_FCNTL=1 -DHAS_POLL=1 -DHAS_SOCKLEN_T=1 \
	-DHAS_GETADDRINFO=1 -DHAS_GETNAMEINFO=1 \
	-DHAS_INET_PTON=1 -DHAS_INET_NTOP=1 -DHAS_MSGHDR_FLAGS=1 -w

ENET_SRCS := callbacks compress host list packet peer protocol unix
ENET_OBJS := $(addprefix $(BUILD)/enet/,$(addsuffix .o,$(ENET_SRCS)))

CORE_OBJS := $(BUILD)/src/room_protocol.o

.PHONY: all test clean

all: $(ENET_OBJS) $(BUILD)/test_protocol

$(BUILD) $(BUILD)/src $(BUILD)/enet:
	mkdir -p $@

$(BUILD)/enet/%.o: $(ENET_DIR)/src/%.c | $(BUILD)/enet
	$(CC) $(ENET_CFLAGS) -c $< -o $@

$(BUILD)/src/%.o: src/%.cpp | $(BUILD)/src
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD)/test_protocol: tests/test_protocol.cpp tests/test_util.hpp $(CORE_OBJS) | $(BUILD)
	$(CXX) $(CXXFLAGS) tests/test_protocol.cpp $(CORE_OBJS) -o $@

test: $(BUILD)/test_protocol
	./$(BUILD)/test_protocol

clean:
	rm -rf $(BUILD)

-include $(wildcard $(BUILD)/src/*.d)

# Makefile for the cap_probe C++ solver library, bench and HTTP service.
# No third-party dependencies: C++17 + POSIX sockets + libc.

CXX      ?= g++
CC       := gcc   # avoid make's built-in 'cc' (the platform ships a wrapper)
AR       ?= ar
RM       ?= rm -f

BUILD    := build
PREFIX   ?= /usr/local
DESTDIR  ?=
INC      := -Iinclude -Isrc
CXXFLAGS := -std=c++17 -O2 -g -Wall -Wextra -Wno-unused-parameter -fPIC -pthread -MMD -MP $(INC)
CFLAGS   := -std=c99 -O2 -Wall -Wextra -Iinclude
LDFLAGS  := -pthread
# Statically bind the C++ runtime so the service binary runs on a bare
# debian:bookworm-slim runtime image.
RUNTIME_STATIC := -static-libstdc++ -static-libgcc

CORE_OBJ := $(BUILD)/cap_core.o $(BUILD)/c_api.o
LIB_A    := $(BUILD)/libcap_probe.a
LIB_SO   := $(BUILD)/libcap_probe.so
BENCH    := $(BUILD)/cap_probe_bench
SERVICE  := $(BUILD)/cap_probe_service
LINKCHK  := $(BUILD)/link_check

DEPS := $(CORE_OBJ:.o=.d)

.PHONY: all lib bench service linkcheck check selfcheck clean install

all: lib bench service linkcheck

lib: $(LIB_A) $(LIB_SO)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/cap_core.o: src/cap_core.cpp include/cap_probe/cap_probe.hpp | $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD)/c_api.o: src/c_api.cpp include/cap_probe/cap_probe.h include/cap_probe/cap_probe.hpp | $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(LIB_A): $(CORE_OBJ)
	$(AR) rcs $@ $^

$(LIB_SO): $(CORE_OBJ)
	$(CXX) -shared -fPIC -Wl,-soname,libcap_probe.so -o $@ $^

bench: $(BENCH)

$(BENCH): bench/bench.cpp $(LIB_A) src/json_min.hpp include/cap_probe/cap_probe.hpp | $(BUILD)
	$(CXX) $(CXXFLAGS) $(RUNTIME_STATIC) $< $(LIB_A) $(LDFLAGS) -o $@

service: $(SERVICE)

$(SERVICE): service/main.cpp service/http.hpp src/json_min.hpp $(LIB_A) \
            include/cap_probe/cap_probe.hpp | $(BUILD)
	$(CXX) $(CXXFLAGS) $(RUNTIME_STATIC) $< $(LIB_A) $(LDFLAGS) -o $@

linkcheck: $(LINKCHK)

$(LINKCHK): examples/link_check.c $(LIB_SO) | $(BUILD)
	$(CC) $(CFLAGS) $< -L$(BUILD) -lcap_probe -Wl,-rpath,'$$ORIGIN' -o $@

# Fast native verification: bench + C link check.  The full scripted
# self-check (also starts the HTTP service) is scripts/selfcheck.sh.
check: bench linkcheck
	$(BENCH) --json > $(BUILD)/bench.json
	$(LINKCHK)

selfcheck:
	bash scripts/selfcheck.sh

install: lib
	install -d $(DESTDIR)$(PREFIX)/include/cap_probe
	install -m 0644 include/cap_probe/cap_probe.h   $(DESTDIR)$(PREFIX)/include/cap_probe/
	install -m 0644 include/cap_probe/cap_probe.hpp $(DESTDIR)$(PREFIX)/include/cap_probe/
	install -d $(DESTDIR)$(PREFIX)/lib
	install -m 0644 $(LIB_A)  $(DESTDIR)$(PREFIX)/lib/
	install -m 0755 $(LIB_SO) $(DESTDIR)$(PREFIX)/lib/

clean:
	$(RM) -rf $(BUILD)

-include $(DEPS)

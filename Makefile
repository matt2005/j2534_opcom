# SPDX-License-Identifier: GPL-3.0-only
.DEFAULT_GOAL := all
.DELETE_ON_ERROR:
SHELL := /bin/sh

CONFIG ?= release
PYTHON ?= python3
CROSS_COMPILE ?=

ifneq ($(CROSS_COMPILE),)
ifeq ($(origin CC),default)
CC := $(CROSS_COMPILE)gcc
endif
ifeq ($(origin CXX),default)
CXX := $(CROSS_COMPILE)g++
endif
endif

# The one place the target OS is decided; everything below keys off TARGET_OS.
TARGET_TRIPLE := $(shell $(CC) -dumpmachine)
ifneq ($(findstring -mingw32,$(TARGET_TRIPLE)),)
TARGET_OS := win32
else ifneq ($(findstring -darwin,$(TARGET_TRIPLE)),)
TARGET_OS := darwin
else ifneq ($(findstring -linux,$(TARGET_TRIPLE)),)
TARGET_OS := linux
else
$(error Unsupported target "$(TARGET_TRIPLE)" from $(CC); expected Linux, macOS or MinGW)
endif

# A Windows target is 32-bit (i686) or 64-bit (x86_64). WIN_BITS names the output files, so
# the two packages can be installed together, and the 64-bit build gets its own build tree.
ifeq ($(TARGET_OS),win32)
ifneq ($(findstring x86_64-,$(TARGET_TRIPLE)),)
WIN_ARCH := x64
WIN_BITS := 64
BUILD_TARGET := win64
else ifneq ($(findstring i686-,$(TARGET_TRIPLE)),)
WIN_ARCH := x86
WIN_BITS := 32
BUILD_TARGET := win32
else
$(error Unsupported Windows target "$(TARGET_TRIPLE)" from $(CC); expected i686 or x86_64 MinGW)
endif
else
BUILD_TARGET := $(TARGET_OS)
endif
BUILD_DIR ?= build/$(BUILD_TARGET)/$(CONFIG)
GENERATED_DIR := $(BUILD_DIR)/generated

ifeq ($(filter $(CONFIG),release debug),)
$(error CONFIG must be release or debug)
endif

CPPFLAGS += -Iinclude -I$(GENERATED_DIR)
CFLAGS += -std=c11 -Wall -Wextra -Werror -MMD -MP
CXXFLAGS += -std=c++11 -Wall -Wextra -Werror -MMD -MP
ifeq ($(CONFIG),debug)
CFLAGS += -Og -g
CXXFLAGS += -Og -g
else
CFLAGS += -O2
CXXFLAGS += -O2
endif

# D2XX=1 builds the FTDI D2XX transport (Transport=d2xx) for Windows and Linux. The library is loaded
# at run time, so the default build has no FTDI dependency and the transport refuses to open. Off by default.
D2XX ?= 0
ifeq ($(D2XX),1)
CPPFLAGS += -DOPCOM_D2XX=1
endif

# WINUSB=1 builds the WinUSB transport (Transport=winusb) for Windows. Off by default. The FT232R protocol
# (platform/ftdi_usb.cpp) is built everywhere so host tests run it on Linux.
WINUSB ?= 0
ifeq ($(WINUSB),1)
CPPFLAGS += -DOPCOM_WINUSB=1
endif

PLATFORM_COMMON := platform/common.cpp platform/d2xx.cpp platform/ftdi_usb.cpp
ENGINE := driver/engine.cpp driver/isotp.cpp driver/settings.cpp opcom/protocol.cpp opcom/session.cpp
CORE := driver/api.cpp driver/exports.cpp $(ENGINE) common/api_trace.cpp
LEGACY := legacy/legacy.cpp legacy/exports.cpp legacy/backend.cpp legacy/dllmain.cpp common/api_trace.cpp

ifeq ($(TARGET_OS),win32)
RC ?= $(CROSS_COMPILE)windres
# The 32-bit baseline is Windows XP SP3 (loader 5.1); the 64-bit baseline is Windows 7 SP1
# (loader 6.1). tools/check_wincompat.py enforces both against the linked images.
ifeq ($(WIN_ARCH),x64)
WIN_NT := 0x0601
SUBSYSTEM_VERSION := 6,--minor-subsystem-version,1
CORE_LDFLAGS := -Wl,--image-base,0x165000000
LEGACY_LDFLAGS := -Wl,--image-base,0x166000000
else
WIN_NT := 0x0501
SUBSYSTEM_VERSION := 5,--minor-subsystem-version,1
CFLAGS += -march=i686 -mtune=generic
CXXFLAGS += -march=i686 -mtune=generic
# The linker's default image base depends on the output path.
CORE_LDFLAGS := -Wl,--image-base,0x65000000
LEGACY_LDFLAGS := -Wl,--image-base,0x66000000
endif
CPPFLAGS += -DWIN32_LEAN_AND_MEAN -DNOMINMAX -DWINVER=$(WIN_NT) -D_WIN32_WINNT=$(WIN_NT)
CPPFLAGS += -D__USE_MINGW_ANSI_STDIO=1
LDFLAGS += -static -static-libgcc -static-libstdc++ -Wl,--no-insert-timestamp
LDFLAGS += -Wl,--major-subsystem-version,$(SUBSYSTEM_VERSION)
LDFLAGS += -Wl,--subsystem,windows
PLATFORM := platform/windows.cpp platform/winusb.cpp
LDLIBS += -lws2_32 -lshell32
NATIVE_LIB := $(BUILD_DIR)/opcom$(WIN_BITS).dll
LEGACY_LIB := $(BUILD_DIR)/odc404$(WIN_BITS).dll
PRODUCTS := $(NATIVE_LIB) $(LEGACY_LIB)
CORE_LINK := driver/opcom$(WIN_BITS).def $(BUILD_DIR)/driver/version.res
LEGACY_LINK := legacy/odc404$(WIN_BITS).def $(BUILD_DIR)/legacy/version.res
else
ifeq ($(TARGET_OS),linux)
CPPFLAGS += -D_GNU_SOURCE
LDLIBS += -ldl
SHARED_EXT := so
else
SHARED_EXT := dylib
endif
PLATFORM := platform/posix.cpp platform/$(TARGET_OS).cpp
CFLAGS += -fPIC -fvisibility=hidden
CXXFLAGS += -fPIC -fvisibility=hidden -fvisibility-inlines-hidden
LDLIBS += -pthread
# COVERAGE=1 instruments the host build for gcov. Pass it on the make command line.
ifeq ($(COVERAGE),1)
CFLAGS += --coverage
CXXFLAGS += --coverage
LDFLAGS += --coverage
endif
NATIVE_LIB := $(BUILD_DIR)/libopcom.$(SHARED_EXT)
LEGACY_LIB := $(BUILD_DIR)/libopcom0404.$(SHARED_EXT)
PRODUCTS := $(NATIVE_LIB) $(LEGACY_LIB)
endif

PLATFORM_SOURCES := $(PLATFORM_COMMON) $(PLATFORM)
objects = $(addprefix $(BUILD_DIR)/,$(patsubst %.c,%.o,$(patsubst %.cpp,%.o,$(1))))
# The 64-bit package registers a ConfigApplication, which opens opcom.ini in Notepad.
ifeq ($(TARGET_OS)-$(WIN_BITS),win32-64)
CONFIG_APP := $(BUILD_DIR)/opcom_config64.exe
CONFIG_APP_OBJECTS := $(call objects,tools/opcom_config.cpp tools/opcom_ini.cpp)
PRODUCTS += $(CONFIG_APP)
$(CONFIG_APP_OBJECTS): $(CONFIG_STAMP) Makefile | check-toolchain
$(CONFIG_APP): $(CONFIG_APP_OBJECTS)
	$(CXX) $(LDFLAGS) -o "$@" $^ $(LDLIBS)
endif
CORE_OBJECTS := $(call objects,$(CORE) $(PLATFORM_SOURCES))
LEGACY_OBJECTS := $(call objects,$(LEGACY) $(PLATFORM_SOURCES))
CONFIG_STAMP := $(BUILD_DIR)/.build-config
VERSION_HEADER := $(GENERATED_DIR)/version.h

.PHONY: FORCE
$(CONFIG_STAMP): FORCE
	@mkdir -p "$(@D)"
	@$(PYTHON) tools/build_config.py "$@" "$(CC)" "$(CXX)" "$(RC)" "$(CPPFLAGS)" "$(CFLAGS)" "$(CXXFLAGS)" "$(LDFLAGS)" "$(LDLIBS)"

$(VERSION_HEADER): FORCE
	@mkdir -p "$(@D)"
	@$(PYTHON) tools/version.py "$@"

$(sort $(CORE_OBJECTS) $(LEGACY_OBJECTS)) $(BUILD_DIR)/tests/abi0404.o $(BUILD_DIR)/tests/abi0500.o: $(CONFIG_STAMP) $(VERSION_HEADER) Makefile
ifeq ($(TARGET_OS),win32)
$(BUILD_DIR)/driver/version.res $(BUILD_DIR)/legacy/version.res: $(CONFIG_STAMP) $(VERSION_HEADER) Makefile
endif

.PHONY: all clean test check-toolchain check-wincompat package
all: $(PRODUCTS) $(BUILD_DIR)/opcom.ini

ifeq ($(TARGET_OS),win32)
$(CORE_OBJECTS) $(LEGACY_OBJECTS): | check-toolchain
check-toolchain:
	@$(PYTHON) tools/check_toolchain.py --arch $(WIN_ARCH) --cc "$(CC)" --cxx "$(CXX)"
else
check-toolchain:
	@true
endif

$(BUILD_DIR)/%.o: %.cpp
	@mkdir -p "$(@D)"
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c "$<" -o "$@"

$(BUILD_DIR)/%.o: %.c
	@mkdir -p "$(@D)"
	$(CC) $(CPPFLAGS) $(CFLAGS) -c "$<" -o "$@"

$(BUILD_DIR)/%.res: %.rc
	@mkdir -p "$(@D)"
	$(RC) $(CPPFLAGS) -i "$<" -o "$@" -O coff

$(NATIVE_LIB): $(CORE_OBJECTS) $(CORE_LINK)
	$(CXX) -shared $(LDFLAGS) $(CORE_LDFLAGS) -o "$@" $^ $(LDLIBS)

$(LEGACY_LIB): $(LEGACY_OBJECTS) $(LEGACY_LINK)
	$(CXX) -shared $(LDFLAGS) $(LEGACY_LDFLAGS) -o "$@" $^ $(LDLIBS)

# Linux needs a device path in COM (/dev/ttyUSBx), so it gets its own template.
ifeq ($(TARGET_OS),linux)
INI_TEMPLATE := opcom.linux.ini
else
INI_TEMPLATE := opcom.ini
endif

$(BUILD_DIR)/opcom.ini: $(INI_TEMPLATE)
	@mkdir -p "$(@D)"
	cp $(INI_TEMPLATE) "$@"

ifneq ($(TARGET_OS),win32)
UNIT_TEST := $(BUILD_DIR)/tests/unit_test
UNIT_OBJECTS := $(call objects,tests/unit_test.cpp tools/opcom_ini.cpp $(ENGINE) common/api_trace.cpp $(PLATFORM_SOURCES))
$(UNIT_OBJECTS): $(CONFIG_STAMP) Makefile
$(UNIT_TEST): $(UNIT_OBJECTS)
	$(CXX) $(LDFLAGS) -o "$@" $^ $(LDLIBS)
HOST_TESTS := $(UNIT_TEST) $(BUILD_DIR)/tests/abi0404.o $(BUILD_DIR)/tests/abi0500.o
LIBRARY_ARGS = --native "$(abspath $(NATIVE_LIB))" --legacy "$(abspath $(LEGACY_LIB))"
# D2XX=1 adds the D2XX transport's host tests. d2xx_test runs once with no FTDI library on the loader
# path, then against tests/fake_ftd2xx.c, which stands in for libftd2xx.so.
D2XX_HOST_TESTS :=
D2XX_RUN :=
ifeq ($(D2XX),1)
D2XX_TEST := $(BUILD_DIR)/tests/d2xx_test
FAKE_D2XX := $(BUILD_DIR)/tests/libftd2xx.so
D2XX_TEST_OBJECTS := $(call objects,tests/d2xx_test.cpp $(PLATFORM_SOURCES))
$(D2XX_TEST_OBJECTS): $(CONFIG_STAMP) Makefile
$(D2XX_TEST): $(D2XX_TEST_OBJECTS)
	$(CXX) $(LDFLAGS) -o "$@" $^ $(LDLIBS)
$(FAKE_D2XX): tests/fake_ftd2xx.c
	@mkdir -p "$(@D)"
	$(CC) $(CPPFLAGS) -shared -fPIC -std=c11 -Wall -Wextra -Werror -O2 -o "$@" $<
D2XX_HOST_TESTS := $(D2XX_TEST) $(FAKE_D2XX)
D2XX_RUN = "$(D2XX_TEST)" missing && LD_LIBRARY_PATH="$(abspath $(BUILD_DIR)/tests)" "$(D2XX_TEST)" present
endif

test: all $(HOST_TESTS) $(D2XX_HOST_TESTS)
	"$(UNIT_TEST)"
	$(D2XX_RUN)
	$(PYTHON) tests/run_tests.py $(LIBRARY_ARGS)
	$(PYTHON) sim/test_sim.py
	$(PYTHON) tools/test_app.py --target sim --native "$(abspath $(NATIVE_LIB))"
check-wincompat package:
	@echo "$@ requires Windows artifacts; use: docker compose run --rm --build opcom-driver" >&2; exit 2
else
test:
	@echo "Unit tests are native host only: make test" >&2; exit 2
check-wincompat: all $(BUILD_DIR)/tests/abi0404.o $(BUILD_DIR)/tests/abi0500.o
	$(PYTHON) tools/check_wincompat.py --arch $(WIN_ARCH) "$(BUILD_DIR)"
package: check-wincompat
	$(PYTHON) tools/package.py --arch $(WIN_ARCH) "$(BUILD_DIR)"
endif

# tools/opcom_probe.cpp: a read-only adapter probe. Not part of `all` or the release packages.
ifeq ($(TARGET_OS),win32)
PROBE := $(BUILD_DIR)/opcom-probe.exe
PROBE_LDFLAGS := -Wl,--subsystem,console
else
PROBE := $(BUILD_DIR)/opcom-probe
PROBE_LDFLAGS :=
endif
PROBE_OBJECTS := $(call objects,tools/opcom_probe.cpp opcom/protocol.cpp $(PLATFORM_SOURCES))
$(PROBE_OBJECTS): $(CONFIG_STAMP) Makefile
$(PROBE): $(PROBE_OBJECTS)
	$(CXX) $(LDFLAGS) $(PROBE_LDFLAGS) -o "$@" $^ $(LDLIBS)
.PHONY: probe
probe: $(PROBE)

# tools/opcom_loopback.cpp: a bench tool (loopback mode, no bus). Sends 90 frames only after loopback is confirmed.
# Not part of `all` or the release packages.
ifeq ($(TARGET_OS),win32)
LOOPBACK := $(BUILD_DIR)/opcom-loopback.exe
else
LOOPBACK := $(BUILD_DIR)/opcom-loopback
endif
LOOPBACK_OBJECTS := $(call objects,tools/opcom_loopback.cpp opcom/protocol.cpp opcom/session.cpp common/api_trace.cpp $(PLATFORM_SOURCES))
$(LOOPBACK_OBJECTS): $(CONFIG_STAMP) Makefile
$(LOOPBACK): $(LOOPBACK_OBJECTS)
	$(CXX) $(LDFLAGS) $(PROBE_LDFLAGS) -o "$@" $^ $(LDLIBS)
.PHONY: loopback
loopback: $(LOOPBACK)

# tools/capture: a logging shim for FTDI's D2XX library, 32-bit Windows only (the original OP-COM
# software is a 32-bit program). Not part of `all` or the release packages.
ifeq ($(TARGET_OS)-$(WIN_BITS),win32-32)
CAPTURE := $(BUILD_DIR)/ftd2xx_capture.dll
CAPTURE_OBJECTS := $(call objects,tools/capture/ftd2xx_capture.cpp)
$(CAPTURE_OBJECTS): $(CONFIG_STAMP) Makefile
$(CAPTURE): $(CAPTURE_OBJECTS)
	$(CXX) -shared $(LDFLAGS) -Wl,--kill-at -o "$@" $^
.PHONY: capture
capture: $(CAPTURE)
else
.PHONY: capture
capture:
	@echo "capture builds only for 32-bit Windows: make CROSS_COMPILE=i686-w64-mingw32- capture" >&2; exit 2
endif

clean:
	$(PYTHON) -c 'import shutil; shutil.rmtree("$(BUILD_DIR)", ignore_errors=True)'

-include $(sort $(CORE_OBJECTS:.o=.d) $(LEGACY_OBJECTS:.o=.d) $(UNIT_OBJECTS:.o=.d) \
    $(BUILD_DIR)/tests/abi0404.d $(BUILD_DIR)/tests/abi0500.d)

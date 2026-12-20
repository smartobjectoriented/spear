# Thin front end to CMake: `make` configures and builds the whole tree in
# $(BUILD). Pass CMake options through CMAKE_ARGS, for example
# make CMAKE_ARGS="-DSPEARKA_GC=OFF -DCMAKE_BUILD_TYPE=Debug".

BUILD ?= build
CMAKE ?= cmake
CMAKE_ARGS ?=
JOBS ?= $(shell nproc 2>/dev/null || echo 4)
PREFIX ?= /usr/local

.PHONY: all configure test install clean distclean

all: configure
	$(CMAKE) --build $(BUILD) -j $(JOBS)

configure:
	$(CMAKE) -S . -B $(BUILD) -DCMAKE_INSTALL_PREFIX=$(PREFIX) $(CMAKE_ARGS)

test: all
	cd $(BUILD) && ctest --output-on-failure -j $(JOBS)

install: all
	$(CMAKE) --install $(BUILD)

clean:
	if [ -d $(BUILD) ]; then $(CMAKE) --build $(BUILD) --target clean; fi

distclean:
	rm -rf $(BUILD)

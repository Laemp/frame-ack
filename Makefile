SHELL := /bin/bash
CXX ?= g++
AR ?= ar
CPPFLAGS += -Iinclude
CXXFLAGS ?= -O2 -std=c++20 -Wall -Wextra -Wpedantic
SRC := src/config.cpp src/protocol.cpp src/transport.cpp src/ethernet.cpp src/join.cpp src/summary.cpp src/run.cpp
OBJ := $(patsubst src/%.cpp,build/%.o,$(SRC))
.PHONY: all clean debug test integration fuzz fuzz-smoke micro
all: build/archlab
build:
	mkdir -p build
build/%.o: src/%.cpp include/archlab.hpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -c $< -o $@
build/libarchlab.a: $(OBJ)
	$(AR) rcs $@ $^
build/archlab: app/main.cpp build/libarchlab.a include/archlab.hpp src/join.hpp src/ethernet.hpp
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< build/libarchlab.a -o $@
build/archlab-debug: app/main.cpp $(SRC) include/archlab.hpp src/ethernet.hpp src/join.hpp src/summary.hpp | build
	$(CXX) $(CPPFLAGS) -std=c++20 -g3 -O0 -fno-omit-frame-pointer -Wall -Wextra app/main.cpp $(SRC) -o $@
debug: build/archlab-debug
build/unit_tests: tests/unit.cpp build/libarchlab.a include/archlab.hpp src/ethernet.hpp
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< build/libarchlab.a -o $@
build/ethernet_tests: tests/ethernet.cpp build/libarchlab.a include/archlab.hpp src/ethernet.hpp
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< build/libarchlab.a -o $@
test: build/unit_tests build/ethernet_tests
	./build/unit_tests
	./build/ethernet_tests
	python3 tests/timing_paths_test.py
	python3 tests/compare_test.py
build/payload_cost: tests/payload_cost.cpp build/libarchlab.a include/archlab.hpp
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< build/libarchlab.a -o $@
micro: build/payload_cost
	./build/payload_cost
integration: all
	python3 tests/integration.py
# Clang compiler-rt provides LLVM libFuzzer on Arch Linux.
build/fuzz_config: tests/fuzz_config.cpp src/config.cpp include/archlab.hpp | build
	clang++ $(CPPFLAGS) -std=c++20 -g -O1 -fno-omit-frame-pointer -fsanitize=fuzzer,address,undefined tests/fuzz_config.cpp src/config.cpp -o $@
fuzz: build/fuzz_config
	mkdir -p build/corpus build/fuzz_artifacts
	cp -n tests/corpus/* build/corpus/ || true
	./build/fuzz_config -max_total_time=30 -max_len=65537 -artifact_prefix=build/fuzz_artifacts/ build/corpus 2>&1 | tee build/fuzz.log; test $${PIPESTATUS[0]} -eq 0
build/fuzz_smoke: tests/fuzz_smoke.cpp src/config.cpp include/archlab.hpp | build
	$(CXX) $(CPPFLAGS) -std=c++20 -g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined tests/fuzz_smoke.cpp src/config.cpp -o $@
fuzz-smoke: build/fuzz_smoke
	./build/fuzz_smoke
clean:
	rm -rf build
-include $(OBJ:.o=.d)

.PHONY: stand-test
stand-test: all
	python3 tests/stand_loop.py

# Static release for baseline AMD64. No build dependencies needed on target.
.PHONY: portable
portable: runtime/bin/archlab-x86_64
runtime/bin/archlab-x86_64: $(SRC) app/main.cpp src/*.hpp include/*.hpp Makefile
	mkdir -p runtime/bin
	$(CXX) -Iinclude -O2 -std=c++20 -Wall -Wextra -Wpedantic -march=x86-64 -mtune=generic -static -s -Wl,--build-id=none app/main.cpp $(SRC) -o $@
	cd runtime && sha256sum bin/archlab-x86_64 > bin/SHA256SUMS

build/join_tests: tests/join.cpp build/libarchlab.a src/join.hpp src/ethernet.hpp src/summary.hpp
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< build/libarchlab.a -o $@
.PHONY: kit-test
kit-test: all build/join_tests
	./build/join_tests
	python3 tests/launcher.py
	bash lab test
	python3 tests/remote_mock.py

.PHONY: frame-cost
build/frame_cost: tests/frame_cost.cpp build/libarchlab.a src/ethernet.hpp
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< build/libarchlab.a -o $@
frame-cost: build/frame_cost
	./build/frame_cost

# Test-only transport. No elevated commands and no traffic outside localhost.
.PHONY: kit-e2e
kit-e2e: all
	sed '/^Session prepare(Config/,$$d' src/join.cpp > build/loop-join.cpp
	echo '}' >> build/loop-join.cpp
	sed -e '/^EthernetTransport::EthernetTransport/,$$d' -e 's/^ether::Codec resolve_peers/[[maybe_unused]] ether::Codec resolve_peers/' src/ethernet.cpp > build/loop-ethernet.cpp
	echo '}' >> build/loop-ethernet.cpp
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) app/main.cpp tests/loop_transport.cpp build/loop-join.cpp build/loop-ethernet.cpp build/{run,protocol,transport,summary,config}.o -o build/test-only-local
	python3 tests/standkit.py

# Explicit inputs keep local results and machine diagnostics out of the kit.
RUNTIME_FILES := runtime/lab runtime/README.md \
	runtime/bin/archlab-x86_64 runtime/bin/SHA256SUMS \
	runtime/libexec/collect.sh runtime/libexec/pick-cpu.sh runtime/libexec/local.sh \
	runtime/notices/GPL-3 runtime/notices/LGPL-2.1 runtime/notices/NOTES.txt \
	runtime/notices/gcc-copyright runtime/notices/glibc-copyright
.PHONY: package package-test
package:
	cd runtime && sha256sum -c bin/SHA256SUMS
	mkdir -p dist
	tar --owner=0 --group=0 --numeric-owner --transform='s,^runtime/,frame-ack-runtime/,' \
	    -czf dist/frame-ack-runtime.tar.gz $(RUNTIME_FILES)

package-test: package
	python3 tests/package_test.py

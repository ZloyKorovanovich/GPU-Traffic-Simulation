CC = gcc
CXX = g++
TRACY ?= 1
SDK = $(subst \,/,$(VULKAN_SDK))
DXC = "$(SDK)/Bin/dxc.exe"
CFLAGS = -std=c99 -Wall -Wextra -Wpedantic -Wshadow -Isrc -Iext/include -isystem ext/tracy -isystem "$(SDK)/Include"
LDLIBS = -Lext/lib -L"$(SDK)/Lib" -lglfw3 -lvulkan-1 -lgdi32 -luser32 -lshell32 -lm
SHADER_FLAGS = -spirv -fspv-target-env=vulkan1.3 -Zpr -HV 2021
SOURCES = src/base.c src/traffic.c src/collision.c src/gpu/gpu.c
INDEX_PASSES = keys radix_count radix_scatter mark_ranges scan_local scan_add
INDEX_SHADERS = $(addprefix out/debug/index_,$(addsuffix .spv,$(INDEX_PASSES)))
SHADERS = out/debug/simulate.spv out/debug/draw_v.spv out/debug/draw_f.spv out/debug/collision_requests.spv $(INDEX_SHADERS)
HUD_SHADERS = out/debug/hud_v.spv out/debug/hud_f.spv
COLLISION_SHADER_HEADERS = shaders/collision.hlsl shaders/collision_index.hlsl shaders/common.hlsl src/traffic_shared.h
TEST_SHADERS = out/debug/check_v.spv out/debug/check_f.spv

HEADERS = src/base.h src/traffic.h src/collision.h src/traffic_shared.h src/gpu/gpu.h src/gpu/profile.h

ifeq ($(TRACY),1)
TRACY_FLAGS = -DTRACY_ENABLE -DTRACY_ON_DEMAND -DTRACY_NO_CALLSTACK -DTRACY_NO_SYSTEM_TRACING
TRACY_OBJECTS = out/debug/TracyClient.o out/debug/profile.o
TRACY_LIBS = -lstdc++ -lws2_32 -ladvapi32 -ldbghelp
APP = out/debug/traffic.exe
TEST = out/debug/test_traffic.exe
else
APP = out/debug/traffic-plain.exe
TEST = out/debug/test_traffic-plain.exe
endif

RELEASE = out/release/traffic.exe
DEBUG_OBJECTS = out/debug/assets.o $(TRACY_OBJECTS)
DEBUG_FLAGS = $(CFLAGS) -O2 -g $(TRACY_FLAGS)

.PHONY: all debug release run test clean
all: debug release
debug: $(APP)
release: $(RELEASE)

out/debug out/release:
	mkdir -p $@

out/debug/assets.o: src/assets.rc maps/city.txt $(SHADERS) $(HUD_SHADERS)
	windres $< -O coff -o $@

out/debug/release-assets.o: src/assets.rc maps/city.txt $(SHADERS)
	windres -DTRAFFIC_RELEASE $< -O coff -o $@

$(APP): $(SOURCES) src/main.c $(HEADERS) $(DEBUG_OBJECTS) Makefile
	$(CC) $(DEBUG_FLAGS) $(SOURCES) src/main.c $(DEBUG_OBJECTS) -o $@ $(LDLIBS) $(TRACY_LIBS)

$(RELEASE): $(SOURCES) src/main.c $(HEADERS) out/debug/release-assets.o Makefile | out/release
	$(CC) $(CFLAGS) -O3 -DNDEBUG -DTRAFFIC_RELEASE -static -s $(SOURCES) src/main.c out/debug/release-assets.o -o $@ $(LDLIBS)

out/debug/TracyClient.o: ext/tracy/TracyClient.cpp | out/debug
	$(CXX) -std=c++17 -O2 -g $(TRACY_FLAGS) -c $< -o $@

out/debug/profile.o: src/gpu/profile.cpp src/gpu/profile.h | out/debug
	$(CXX) -std=c++17 -O2 -g $(TRACY_FLAGS) -isystem ext/tracy -isystem "$(SDK)/Include" -c $< -o $@

out/debug/index_%.spv: shaders/build_index.hlsl $(COLLISION_SHADER_HEADERS) | out/debug
	$(DXC) $(SHADER_FLAGS) -T cs_6_0 -E $* -fspv-entrypoint-name=cs_main $< -Fo $@

out/debug/collision_requests.spv: shaders/collision_requests.hlsl $(COLLISION_SHADER_HEADERS) | out/debug
	$(DXC) $(SHADER_FLAGS) -T cs_6_0 -E cs_main $< -Fo $@

out/debug/simulate.spv: shaders/simulate.hlsl $(COLLISION_SHADER_HEADERS) | out/debug
	$(DXC) $(SHADER_FLAGS) -T cs_6_0 -E cs_main $< -Fo $@

out/debug/draw_v.spv: shaders/draw.hlsl shaders/common.hlsl src/traffic_shared.h | out/debug
	$(DXC) $(SHADER_FLAGS) -T vs_6_0 -E vs_main $< -Fo $@

out/debug/draw_f.spv: shaders/draw.hlsl shaders/common.hlsl src/traffic_shared.h | out/debug
	$(DXC) $(SHADER_FLAGS) -T ps_6_0 -E fs_main $< -Fo $@

out/debug/hud_v.spv: shaders/hud.hlsl src/traffic_shared.h | out/debug
	$(DXC) $(SHADER_FLAGS) -T vs_6_0 -E vs_main $< -Fo $@

out/debug/hud_f.spv: shaders/hud.hlsl src/traffic_shared.h | out/debug
	$(DXC) $(SHADER_FLAGS) -T ps_6_0 -E fs_main $< -Fo $@

out/debug/check_v.spv: tests/check_traffic.hlsl tests/traffic_checks.h shaders/collision_index.hlsl shaders/common.hlsl src/traffic_shared.h | out/debug
	$(DXC) $(SHADER_FLAGS) -T vs_6_0 -E vs_main $< -Fo $@

out/debug/check_f.spv: tests/check_traffic.hlsl tests/traffic_checks.h shaders/collision_index.hlsl shaders/common.hlsl src/traffic_shared.h | out/debug
	$(DXC) $(SHADER_FLAGS) -T ps_6_0 -E fs_main $< -Fo $@

$(TEST): $(SOURCES) tests/test_traffic.c tests/traffic_checks.h $(HEADERS) $(DEBUG_OBJECTS) Makefile
	$(CC) $(DEBUG_FLAGS) -DTRAFFIC_TEST $(SOURCES) tests/test_traffic.c $(DEBUG_OBJECTS) -o $@ $(LDLIBS) $(TRACY_LIBS)

# Make parses the optional car count in "make run 10000" as a second goal.
ifeq ($(firstword $(MAKECMDGOALS)),run)
run_count := $(word 2,$(MAKECMDGOALS))
ifneq ($(run_count),)
non_digits := $(subst 0,,$(subst 1,,$(subst 2,,$(subst 3,,$(subst 4,,$(subst 5,,$(subst 6,,$(subst 7,,$(subst 8,,$(subst 9,,$(run_count)))))))))))
ifneq ($(non_digits)$(word 3,$(MAKECMDGOALS)),)
$(error Usage: make run [car-count])
endif
.PHONY: $(run_count)
$(run_count):
	@:
endif
endif

run: debug
	./$(APP) $(if $(run_count),--cars $(run_count)) $(if $(MAP),--map "$(MAP)")

test: all $(TEST) $(TEST_SHADERS)
	for shader in $(SHADERS) $(HUD_SHADERS) $(TEST_SHADERS); do "$(SDK)/Bin/spirv-val.exe" --target-env vulkan1.3 "$$shader" || exit; done
	./$(TEST)
	./$(APP) --hidden --debug --frames 120 --fixed
	./$(RELEASE) --hidden --fixed --frames 10
	./$(RELEASE) --map tests/signals.txt --cars 1 --hidden --fixed --frames 10

clean:
	powershell -NoProfile -Command "Remove-Item -Path out/debug/*.exe,out/debug/*.spv,out/debug/*.o,out/release/traffic.exe -ErrorAction SilentlyContinue"

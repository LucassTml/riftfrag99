CXX ?= g++
VERSION ?= $(shell git describe --tags --always 2>/dev/null || echo dev)
CXXFLAGS ?= -O2
# -MMD -MP: rebuild whatever includes a header that changed
FLAGS := -std=c++20 -Wall -Wextra -MMD -MP -Isrc $(CXXFLAGS)
SDL_CFLAGS = $(shell pkg-config --cflags sdl2)
SDL_LIBS = $(shell pkg-config --libs sdl2)

TARGET := riftfrag
SRCS := src/main.cpp src/map_arena.cpp src/physics.cpp src/bot_ai.cpp src/textures.cpp src/audio.cpp src/net.cpp src/renderer.cpp
OBJS := $(SRCS:.cpp=.o)

# The simulation and networking need no SDL, so neither do the tests
CORE := src/map_arena.o src/physics.o src/bot_ai.o src/net.o
TESTS := tests/unit_tests tests/map_tests tests/net_tests tests/soak

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CXX) $(FLAGS) $(LDFLAGS) -o $@ $^ $(SDL_LIBS) -lGL -lm -pthread

src/main.o: FLAGS += -DRF_VERSION='"$(VERSION)"'
src/main.o src/audio.o src/renderer.o: FLAGS += $(SDL_CFLAGS)
%.o: %.cpp
	$(CXX) $(FLAGS) -c $< -o $@

tests/%: tests/%.o $(CORE)
	$(CXX) $(FLAGS) $(LDFLAGS) -o $@ $^ -lm -pthread

tests: $(TESTS)

# One target per network test and per map, so "make -j check" runs them side by side
NET_CHECKS := $(addprefix check-net-,speed hiccup botcap names rejoin spectate lms chat xp ctf fuzzhost fuzzclient)
SOAK_CHECKS := $(addprefix check-soak-,0 1 2 3 4 5 6 7 8 9 10)

check: check-unit check-maps $(NET_CHECKS) $(SOAK_CHECKS)
check-unit: tests/unit_tests
	./tests/unit_tests
check-maps: tests/map_tests
	./tests/map_tests
$(NET_CHECKS): check-net-%: tests/net_tests
	./tests/net_tests $*
$(SOAK_CHECKS): check-soak-%: tests/soak
	./tests/soak $* 20

clean:
	rm -f $(OBJS) $(OBJS:.o=.d) $(TARGET) $(TESTS) tests/*.o tests/*.d

-include $(OBJS:.o=.d) $(wildcard tests/*.d)

.PHONY: all tests check check-unit check-maps $(NET_CHECKS) $(SOAK_CHECKS) clean
.SECONDARY:

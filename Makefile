CXX := g++
CXXFLAGS := -std=c++20 -O2 -Wall -Wextra $(shell pkg-config --cflags sdl2)
LDFLAGS := $(shell pkg-config --libs sdl2) -lGL -lm

TARGET := riftfrag
SRCS := src/main.cpp src/map_arena.cpp src/physics.cpp src/bot_ai.cpp src/textures.cpp src/audio.cpp src/net.cpp src/renderer.cpp
OBJS := $(SRCS:.cpp=.o)

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDFLAGS)

src/%.o: src/%.cpp src/game_types.h
	$(CXX) $(CXXFLAGS) -c $< -o $@

clean:
	rm -f $(OBJS) $(TARGET)

.PHONY: all clean

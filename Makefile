CXX ?= g++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra
PKG_CFLAGS := $(shell pkg-config --cflags x11 xft 2>/dev/null)
PKG_LIBS   := $(shell pkg-config --libs x11 xft 2>/dev/null)

ifeq ($(PKG_LIBS),)
PKG_LIBS := -lX11 -lXft -lfontconfig
endif

TARGET := ascii-wallpaper
SRCS   := src/main.cpp
OBJS   := $(SRCS:.cpp=.o)

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(PKG_LIBS)

src/%.o: src/%.cpp
	$(CXX) $(CXXFLAGS) $(PKG_CFLAGS) -c -o $@ $<

clean:
	rm -f $(OBJS) $(TARGET)

.PHONY: all clean

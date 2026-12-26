CC ?= gcc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Wpedantic
CPPFLAGS += -Iinclude
SRCS = src/main.c src/scanner.c src/comparator.c
TARGET = dupfinder

ifeq ($(OS),Windows_NT)
	TARGET = dupfinder.exe
	LDFLAGS += -static -s
	LDLIBS += -lshell32 -lole32
endif

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SRCS) include/scanner.h include/comparator.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SRCS) $(LDFLAGS) $(LDLIBS) -o $(TARGET)

clean:
	rm -f dupfinder dupfinder.exe *.o *.obj

CC      ?= gcc
CFLAGS  := -O2 -Wall -Wextra -I../main $(shell pkg-config --cflags sdl2)
LDFLAGS := $(shell pkg-config --libs sdl2)

TARGET  := bit_preview
SRCS    := preview.c ../main/bit_renderer.c

all: $(TARGET)

$(TARGET): $(SRCS) ../main/bit_renderer.h ../main/board_pins.h
	$(CC) $(CFLAGS) $(SRCS) -o $(TARGET) $(LDFLAGS)

run: $(TARGET)
	./$(TARGET)

clean:
	rm -f $(TARGET)

.PHONY: all run clean

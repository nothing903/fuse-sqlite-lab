CC ?= gcc
CFLAGS ?= -Wall -Wextra -O2 -g
CFLAGS += -D_FILE_OFFSET_BITS=64 $(shell pkg-config fuse3 --cflags)
LDLIBS += $(shell pkg-config fuse3 --libs) -lsqlite3

TARGET = sqlitefs

all: $(TARGET)

$(TARGET): src/sqlitefs.c
	$(CC) $(CFLAGS) -o $@ $< $(LDLIBS)

test: $(TARGET)
	python3 tests/test_fuse.py --mount ./mount

clean:
	rm -f $(TARGET)

.PHONY: all clean test
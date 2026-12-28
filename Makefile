# OpenCreator Notifier - native core for the Creator 5 (Ingenic X2600E, MIPS32r2 LE)
#
#   (or, with Zig: sh build.sh)
#   make CROSS_COMPILE=/path/to/mips-xburst2-linux-gnu-
#   make STATIC=0 ...        # dynamic link (if the toolchain has no libcrypt.a)
#
# Output: scripts/oc-notifier (next to scripts/start.sh)

CROSS_COMPILE ?= mips-xburst2-linux-gnu-
CC      := $(CROSS_COMPILE)gcc
STRIP   := $(CROSS_COMPILE)strip
STATIC  ?= 1

CFLAGS  ?= -Os -Wall -Wextra -mips32r2 -mhard-float -mnan=2008 -ffunction-sections -fdata-sections -pthread
LDFLAGS ?= -Wl,--gc-sections
ifeq ($(STATIC),1)
LDFLAGS += -static
endif
LDLIBS  := -lcrypt -lpthread

TARGET  := scripts/oc-notifier
SRC     := src/notifier.c src/json.c src/util.c src/macros.c src/happyscreen.c src/happypage.c
HDR     := $(wildcard src/*.h)

all: $(TARGET)

$(TARGET): $(SRC) $(HDR)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(SRC) $(LDLIBS)
	$(STRIP) $@
	chmod 755 $@
	@ls -l $@

clean:
	rm -f $(TARGET)

.PHONY: all clean

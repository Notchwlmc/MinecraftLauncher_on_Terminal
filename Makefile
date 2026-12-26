CC      := gcc
CFLAGS  := -O2 -Wall -Wextra -Wno-format-truncation -D_GNU_SOURCE -Isrc

UNAME_S := $(shell uname -s)
PLATFORM := posix

ifeq ($(OS),Windows_NT)
    PLATFORM := win
else ifneq (,$(findstring MINGW,$(UNAME_S)))
    PLATFORM := win
else ifneq (,$(findstring MSYS,$(UNAME_S)))
    PLATFORM := win
else ifneq (,$(findstring CYGWIN,$(UNAME_S)))
    PLATFORM := win
endif

COMMON_SRCS := src/main.c \
               src/auth.c \
               src/config.c \
               src/detect.c \
               src/download.c \
               src/http.c \
               src/launch.c \
               src/manifest.c \
               src/md5.c \
               src/sha1.c \
               src/tui.c \
               src/version_detail.c

ifeq ($(PLATFORM),win)
    SRCS   := $(COMMON_SRCS) src/platform_win32.c
    TARGET := voxelterm.exe
else
    SRCS   := $(COMMON_SRCS) src/platform_posix.c
    TARGET := voxelterm
endif

OBJS := $(SRCS:.c=.o)

ifeq ($(STATIC),1)
    CFLAGS += -DCURL_STATICLIB
    LIBS   := $(shell pkg-config --static --libs libcurl libcjson) -lpthread -lm
else
    LIBS   := $(shell pkg-config --libs libcurl libcjson) -lpthread -lm
endif

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(LIBS)

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJS) $(TARGET)

.PHONY: all clean
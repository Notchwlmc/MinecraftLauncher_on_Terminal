ifeq ($(OS),Windows_NT)
SHELL := C:/msys64/usr/bin/bash.exe
export MSYSTEM := UCRT64
export PATH := /ucrt64/bin:/usr/bin:$(PATH)
RM := C:/msys64/usr/bin/rm.exe -f
else
RM := rm -f
endif

CC      = gcc
CFLAGS  = -O2 -Wall -Wextra -Wno-format-truncation -D_GNU_SOURCE -DCURL_STATICLIB \
          -Isrc -IC:/msys64/ucrt64/include
TARGET  = mclot.exe

CURL_LIBS := $(shell pkg-config --static --libs libcurl)
LIBS       = $(CURL_LIBS) -lcjson -lpthread -lm

SRCS = src/main.c \
       src/http.c \
       src/manifest.c \
       src/version_detail.c \
       src/download.c \
       src/launch.c \
       src/md5.c \
       src/sha1.c \
       src/platform_win32.c \
       src/detect.c \
       src/config.c \
       src/auth.c \
       src/tui.c

OBJS = $(SRCS:.c=.o)

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) -static -o $@ $^ $(LIBS)

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	$(RM) $(OBJS) $(TARGET)

.PHONY: all clean
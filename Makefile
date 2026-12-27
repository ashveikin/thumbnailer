CC = gcc
CFLAGS = -Wall -Wextra -g -std=c99
LDLIBS = -lcrypto -lavformat -lavcodec -lavutil -lswscale -lavfilter

TARGET = thumbnailer
SRCS = thumbnailer.c
OBJS = $(SRCS:.c=.o)

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(OBJS) -o $@ $(LDLIBS)

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJS) $(TARGET)

CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra -Wpedantic
all: server worker client
server: src/server.c src/net.c src/net.h src/journal.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -pthread -o $@ src/server.c src/net.c
worker: src/worker.c src/net.c src/net.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ src/worker.c src/net.c
client: src/client.c src/net.c src/net.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ src/client.c src/net.c
clean:
	rm -f server worker client
.PHONY: all clean

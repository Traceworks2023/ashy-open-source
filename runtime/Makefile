CC      = cc
CFLAGS  = -Os -std=c99 -DNDEBUG -ffunction-sections -fdata-sections
LDFLAGS = -Wl,-dead_strip

all: ashy ashyvm ashyc

ashy: ashy-nano.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o ashy ashy-nano.c

ashyvm: ashyvm.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o ashyvm ashyvm.c

ashyc: ashyc.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o ashyc ashyc.c

install: all
	cp ashy ashyvm ashyc /usr/local/bin/

clean:
	rm -f ashy ashyvm ashyc

.PHONY: all install clean

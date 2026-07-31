CC      = cc
CFLAGS  = -Os -std=c99 -DNDEBUG -ffunction-sections -fdata-sections
LDFLAGS = -Wl,-dead_strip

all: win ashyvm ashyc

win: win.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o win win.c

ashyvm: ashyvm.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o ashyvm ashyvm.c

ashyc: ashyc.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o ashyc ashyc.c

install: all
	cp win ashyvm ashyc /usr/local/bin/

clean:
	rm -f win ashyvm ashyc

.PHONY: all install clean

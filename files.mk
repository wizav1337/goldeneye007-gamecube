SRC_GAME := $(wildcard src/game/*.c) $(wildcard gcgame/*.c)
SRC_LIB := $(wildcard src/libultra/audio/*.c) $(wildcard src/libultrare/audio/*.c) $(wildcard src/libultra/gu/*.c) \
	src/libultrare/io/vitbl.c src/libultrare/libc/xprintf.c src/libultra/libc/xlitob.c src/libultra/libc/xldtob.c
SRC_ASSETS := assets/font_chardatae.c assets/font_chardataj.c assets/font_dl.c assets/rarewarelogo.c
SRC_ENGINE := src/init.c src/sched.c src/audi.c src/snd.c src/music.c src/joy.c src/fr.c src/cfb.c src/stacks.c src/boss.c \
	src/mema.c src/memp.c src/deb.c src/debugmenu.c src/speed_graph.c src/token.c src/str.c src/sprintf.c src/ramrom.c

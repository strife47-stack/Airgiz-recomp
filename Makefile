# Build the native game. Step 1: `make recomp DISC=<folder of extracted disc files>`
# Step 2: `make -j8`   Output: build/airgiz
CC ?= gcc
CFLAGS ?= -O2 -w -Iruntime
SDL_CONFIG ?= sdl2-config
ifeq ($(NO_SDL),1)
  CFLAGS += -DAIRGIZ_NO_SDL
else
  CFLAGS += $(shell $(SDL_CONFIG) --cflags)
  LDFLAGS += $(shell $(SDL_CONFIG) --libs)
endif
MODULES = BOOT:SLUS_008.09 TOP00:TOP00.EXE EZ00:EZ00.EXE BATFLG00:BATFLG00.EXE BATPNL00:BATPNL00.EXE RPG00:RPG00.EXE
GEN_SRC = $(wildcard gen/*/*.c)
RT_SRC = $(wildcard runtime/*.c)
OBJ = $(patsubst %.c,build/%.o,$(RT_SRC) $(GEN_SRC))

build/airgiz: $(OBJ)
	$(CC) -o $@ $^ $(LDFLAGS)

# Windows build (cross-compile): make windows SDL_WIN=<SDL2-devel-mingw>/x86_64-w64-mingw32
WIN_CC = x86_64-w64-mingw32-gcc
WIN_OBJ = $(patsubst %.c,build/win/%.o,$(RT_SRC) $(GEN_SRC))
windows: build/win/airgiz.exe
build/win/airgiz.exe: $(WIN_OBJ)
	$(WIN_CC) -o $@ $^ -L$(SDL_WIN)/lib -lmingw32 -lSDL2main -lSDL2 -lopengl32 -static-libgcc -Wl,-Bstatic -lwinpthread -Wl,-Bdynamic
	cp $(SDL_WIN)/bin/SDL2.dll build/win/
build/win/gen/%.o: gen/%.c
	@mkdir -p $(dir $@)
	$(WIN_CC) -O2 -w -Iruntime -I$(dir $<) -c $< -o $@
build/win/runtime/%.o: runtime/%.c runtime/*.h
	@mkdir -p $(dir $@)
	$(WIN_CC) -O2 -w -Iruntime -I$(SDL_WIN)/include/SDL2 -Dmain=SDL_main -c $< -o $@

build/gen/%.o: gen/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -I$(dir $<) -c $< -o $@

build/runtime/%.o: runtime/%.c runtime/*.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

recomp:
	@test -n "$(DISC)" || (echo "usage: make recomp DISC=<folder with SLUS_008.09 and *.EXE>"; exit 1)
	@for m in $(MODULES); do n=$${m%%:*}; f=$${m##*:}; rm -rf gen/$$n; python3 tools/psxrecomp.py "$(DISC)/$$f" $$n gen/$$n || exit 1; done

clean:
	rm -rf build

.PHONY: recomp clean windows

# ---------------------------------------------------------------------------
# Launcher release (RecompLauncher): contains NO game code. The player's setup
# step (airgiz-setup) recompiles their own disc into game.dll with TinyCC.
#   make release-windows SDL_WIN=<SDL2 mingw> TCC_SRC=<tinycc tree, cross-built> TCC_WIN=<tinycc tree, Windows build>
VERSION ?= 0.1.2
REL = build/release/Airgiz-recomp
RT_REL_SRC = $(filter-out runtime/game_glue.c,$(RT_SRC))
WIN_REL_OBJ = $(patsubst %.c,build/winrel/%.o,$(RT_REL_SRC))
build/winrel/runtime/%.o: runtime/%.c runtime/*.h
	@mkdir -p $(dir $@)
	$(WIN_CC) -O2 -w -Iruntime -I$(SDL_WIN)/include/SDL2 -Dmain=SDL_main -DAIRGIZ_GAME_DLL -c $< -o $@
WINDRES ?= x86_64-w64-mingw32-windres
build/res/%.o: assets/%.rc assets/airgiz.rc assets/airgiz.ico
	@mkdir -p build/res
	$(WINDRES) -I assets $< -O coff -o $@
build/hooks_table.h: tools/hooks.txt
	@mkdir -p build
	awk 'BEGIN{print "static const PsxHook HOOKS[] = {"} /^[^#]/ && NF>=3 {printf "    {\"%s\", 0x%s, \"%s\"},\n",$$1,$$2,$$3; n++} END{print "};\n#define NHOOKS " n}' $< > $@
release-windows: $(WIN_REL_OBJ) build/hooks_table.h build/res/game.o build/res/setup.o
	rm -rf $(REL) && mkdir -p $(REL)/sdk $(REL)/tcc/include $(REL)/tcc/lib
	$(WIN_CC) -o $(REL)/airgiz.exe $(WIN_REL_OBJ) build/res/game.o -L$(SDL_WIN)/lib -lmingw32 -lSDL2main -lSDL2 -lopengl32 -static-libgcc -Wl,-Bstatic -lwinpthread -Wl,-Bdynamic
	$(WIN_CC) -O2 -w -Ibuild -Itools -Iruntime -I$(TCC_SRC) -o $(REL)/airgiz-setup.exe tools/setup.c tools/psxrecomp.c runtime/disc.c build/res/setup.o $(TCC_WIN)/libtcc.dll -static-libgcc
	cp $(SDL_WIN)/bin/SDL2.dll $(TCC_WIN)/libtcc.dll $(REL)/
	cp runtime/psx_runtime.h runtime/psx_api.h runtime/game_glue.c $(REL)/sdk/
	cp -r $(TCC_SRC)/include/* $(TCC_SRC)/win32/include/* $(REL)/tcc/include/
	cp $(TCC_SRC)/x86_64-win32-libtcc1.a $(REL)/tcc/lib/libtcc1.a
	cp $(TCC_SRC)/win32/lib/*.def $(REL)/tcc/lib/
	cp $(TCC_SRC)/COPYING $(REL)/tcc/COPYING-TinyCC.txt
	cp launcher/recomplauncher.json launcher/README-PLAYERS.txt $(REL)/
	cd build/release && rm -f Airgiz-recomp-v$(VERSION)-Windows-x64.zip && zip -qr Airgiz-recomp-v$(VERSION)-Windows-x64.zip Airgiz-recomp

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

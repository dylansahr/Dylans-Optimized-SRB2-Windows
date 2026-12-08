# SDL3 platform and audio backends.
makedir:=$(makedir)/SDL3
sources+=$(call List,sdl/Sourcefile) sdl/mixer_sound.c
opts+=-DDIRECTFULLSCREEN -DHAVE_SDL -DHAVE_MIXER

ifdef SDL3_MIDI
opts+=-DHAVE_SDL3_MIDI
endif

ifndef NOHW
sources+=sdl/ogl_sdl.c
endif

ifndef NOTHREADS
opts+=-DHAVE_THREADS
sources+=sdl/i_threads.c
endif

SDL_CFLAGS?=$(shell $(PKG_CONFIG) --cflags sdl3 sdl3-mixer)
SDL_LDFLAGS?=$(shell $(PKG_CONFIG) $(if $(STATIC),--static) --libs sdl3 sdl3-mixer)
$(eval $(call Propogate_flags,SDL))

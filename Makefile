# minidvd - tiny DVD player (static binary with uClibc)
#
#   make              configure + build the bundled libraries, then minidvd
#   make libs         only build the bundled libraries
#   make clean        remove minidvd objects/binary
#   make libs-clean   run 'make clean' in every bundled library
#   make distclean    clean + remove all configure output from the libraries
#
# Overridable on the command line, e.g.
#   make CC=/opt/uclibc/bin/i386-linux-gcc HOST=i386-linux-uclibc
#
#   CC          compiler used for minidvd AND the bundled libraries
#   HOST        autoconf --host triplet, only needed when cross compiling
#   LIB_CFLAGS  CFLAGS for the bundled libraries
#   LIB_LDFLAGS LDFLAGS for the bundled libraries
#   X11_LIBS    X11 link line (defaults to pkg-config xrender xext x11, else -lXrender -lXext -lX11)
#   STATIC      '-static' to link statically; default only for uClibc compilers

CC ?= gcc
ifeq ($(origin CC),default)
CC = gcc
endif

BINDIR = /usr/bin
HOST   ?=

TARGET_MACHINE := $(shell $(CC) -dumpmachine)

ifeq ($(findstring x86_64,$(TARGET_MACHINE)),x86_64)

ELF_FORMAT = elf64-x86-64
ELF_ARCH   = i386:x86-64

else ifneq ($(findstring i386,$(TARGET_MACHINE)),)

ELF_ARCH   = i386
CFLAGS += -fno-builtin-pow -fno-builtin-exp

else ifneq ($(findstring i686,$(TARGET_MACHINE)),)

ELF_FORMAT = elf32-i386
ELF_ARCH   = i386

else

$(error Unsupported target: $(TARGET_MACHINE))

endif

# uClibc: fully static binary, and its clock_gettime lacks CLOCK_MONOTONIC.
# Everything else (glibc, ...): normal dynamically linked binary.
ifneq ($(findstring uclibc,$(TARGET_MACHINE)),)
STATIC ?= -static
CFLAGS += -DCLOCK_MONOTONIC=CLOCK_REALTIME
else
STATIC ?=
endif

# ---------------------------------------------------------------------------
# Bundled libraries
# ---------------------------------------------------------------------------

DVDCSS_DIR  = libdvdcss-1.4.3
DVDREAD_DIR = libdvdread-5.0.3

DVDCSS_A       = $(DVDCSS_DIR)/.libs/libdvdcss.a
DVDREAD_A      = $(DVDREAD_DIR)/.libs/libdvdread.a

# link order matters for static archives: users before providers
LIB_ARCHIVES = $(DVDREAD_A) $(DVDCSS_A)

LIB_CFLAGS  ?= -pipe -Os -Wall -D_BSD_SOURCE -D_GNU_SOURCE -D__KERNEL_STRICT_NAMES \
               -ffunction-sections -fdata-sections
LIB_LDFLAGS ?= $(STATIC) -Wl,--gc-sections,--sort-common,-s

# Common configure invocation for all libraries (run inside the lib dir).
CONFIGURE = CC="$(CC)" CFLAGS="$(LIB_CFLAGS)" LDFLAGS="$(LIB_LDFLAGS)" \
            $(SHELL) ./configure --prefix=/usr --disable-silent-rules \
            --disable-shared --enable-static $(if $(HOST),--host=$(HOST))

# git checkouts scramble timestamps; never let the generated Makefiles try
# to re-run aclocal/automake/autoconf/autoheader.
NO_AUTOTOOLS = ACLOCAL=true AUTOMAKE=true AUTOCONF=true AUTOHEADER=true

# Anything that changes how the libraries are configured goes in here. When it
# changes, the libraries are reconfigured automatically.
LIB_CONFIG_SIG = $(CC)|$(HOST)|$(LIB_CFLAGS)|$(LIB_LDFLAGS)
LIB_STAMP_SIG  = .minidvd-config
LIB_STAMP      = .minidvd-configured

# ---------------------------------------------------------------------------
# minidvd
# ---------------------------------------------------------------------------

SRCS = minidvd.c audio/audio.c audio/pcm.c mpeg12dec/mpeg12dec.c ac3stereo/ac3stereo.c

# audio/audio.c: backends + tinyalsa buffer geometry used by minidvd
# (period 4096 frames x 4, start after 8192 frames, stop below 16384)
AUDIO_CFLAGS = -DAUDIO_HAVE_TINYALSA -DAUDIO_HAVE_OSS \
		-DAUDIO_TINYALSA_PERIOD_SIZE=4096 -DAUDIO_TINYALSA_PERIOD_COUNT=4 \
		-DAUDIO_TINYALSA_START_THRESHOLD=8192 -DAUDIO_TINYALSA_STOP_THRESHOLD=16384

OBJS= $(SRCS:.c=.o)

# The video decoder is most of the work and plain C: -O2 instead of -Os makes
# it about a quarter faster for some 10 KB. (make MPEG12_OPT=-Os: smallest)
MPEG12_OPT ?= -O2
mpeg12dec/mpeg12dec.o: CFLAGS += $(MPEG12_OPT)


TARGET = minidvd

CFLAGS += -Wall -Wunused -std=gnu99 -I./$(DVDREAD_DIR)/src -I./ \
		-I./mpeg12dec -I./ac3stereo -I./audio -I./xbmfont \
		-Os -ffunction-sections -fdata-sections -Wno-deprecated-declarations \
		-ffast-math -fno-math-errno \
		$(AUDIO_CFLAGS) $(EXTRA_CFLAGS)

X11_LIBS ?= $(shell pkg-config $(if $(STATIC),--static) --libs xrender xext x11 2>/dev/null || echo -lXrender -lXext -lX11)

# make SMALL_FONTS=1 : only the 6x13 font (scaled on large screens), about 17 KB smaller
ifeq ($(SMALL_FONTS),1)
CFLAGS += -DMINIDVD_SMALL_FONTS
endif

LDFLAGS = $(STATIC) -Wl,--gc-sections,--sort-common,-s
LDLIBS  = $(LIB_ARCHIVES) $(X11_LIBS) -lm

.PHONY: all libs clean libs-clean distclean install test-ifo FORCE

all: $(TARGET)

$(TARGET): $(OBJS) $(LIB_ARCHIVES)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(LDFLAGS) $(LDLIBS)

# library headers must be in place (and configured) before compiling
$(OBJS): | $(DVDCSS_DIR)/$(LIB_STAMP) $(DVDREAD_DIR)/$(LIB_STAMP)

libs: $(LIB_ARCHIVES)

# --- configuration signature: rewritten only when the settings change ------

%/$(LIB_STAMP_SIG): FORCE
	@echo '$(LIB_CONFIG_SIG)' | cmp -s - $@ || echo '$(LIB_CONFIG_SIG)' > $@

# --- libdvdcss ---------------------------------------------------------------

$(DVDCSS_DIR)/$(LIB_STAMP): $(DVDCSS_DIR)/$(LIB_STAMP_SIG)
	cd $(DVDCSS_DIR) && $(CONFIGURE) ac_cv_func_dlopen=no
	$(MAKE) -C $(DVDCSS_DIR) $(NO_AUTOTOOLS) clean
	touch $@

$(DVDCSS_A): $(DVDCSS_DIR)/$(LIB_STAMP) FORCE
	$(MAKE) -C $(DVDCSS_DIR) $(NO_AUTOTOOLS) libdvdcss.la

# --- libdvdread (linked directly against the bundled libdvdcss) ---------------

$(DVDREAD_DIR)/$(LIB_STAMP): $(DVDREAD_DIR)/$(LIB_STAMP_SIG) $(DVDCSS_DIR)/$(LIB_STAMP)
	cd $(DVDREAD_DIR) && CPPFLAGS="-I$(CURDIR)/$(DVDCSS_DIR)/src" \
		$(CONFIGURE) --with-libdvdcss \
		CSS_CFLAGS="-I$(CURDIR)/$(DVDCSS_DIR)/src" \
		CSS_LIBS="-L$(CURDIR)/$(DVDCSS_DIR)/.libs -ldvdcss"
		$(MAKE) -C $(DVDREAD_DIR) $(NO_AUTOTOOLS) clean
	touch $@

# libdvdread links against the bundled libdvdcss (CSS_LIBS): build that first
$(DVDREAD_A): $(DVDREAD_DIR)/$(LIB_STAMP) $(DVDCSS_A) FORCE
	$(MAKE) -C $(DVDREAD_DIR) $(NO_AUTOTOOLS) libdvdread.la

# ---------------------------------------------------------------------------

# unit test: title map (cells/chapters) built from in-memory IFO tables
test-ifo: $(LIB_ARCHIVES)
	$(CC) $(CFLAGS) -Wno-pointer-sign -o tests/ifo_map_test tests/ifo_map_test.c \
		$(filter-out minidvd.c,$(SRCS)) $(LDLIBS)
	./tests/ifo_map_test

install: $(TARGET)
	install -d $(DESTDIR)$(BINDIR)
	install -m 755 $(TARGET) $(DESTDIR)$(BINDIR)/

clean:
	rm -f $(TARGET) $(OBJS) tests/ifo_map_test

libs-clean:
	for d in $(DVDCSS_DIR) $(DVDREAD_DIR); do \
		if [ -f $$d/Makefile ]; then $(MAKE) -C $$d $(NO_AUTOTOOLS) clean; fi; \
	done

distclean: clean
	for d in $(DVDCSS_DIR) $(DVDREAD_DIR); do \
		if [ -f $$d/Makefile ]; then $(MAKE) -C $$d $(NO_AUTOTOOLS) distclean; fi; \
		rm -f $$d/$(LIB_STAMP) $$d/$(LIB_STAMP_SIG); \
	done

FORCE:

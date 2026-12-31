# Copied from the model library's Makefile, with
# SUITE, PROJECT, the dependency block and the gates changed and nothing else.
# Where a comment below says something was measured "here" - an object count,
# a test count, a flag's effect on codegen - the measurement was model's. The
# gates that make those claims checkable (check-aliasing, check-stamps,
# check-symbols) run in this tree, and they are what this library relies on;
# the numbers in the prose are not.

SUITE := ghoti.io
PROJECT := font

# The libraries whose headers this one may include and whose shared objects it
# may link (check-edges), as a regular expression alternation. Itself is always
# allowed. It is the sources' own includes plus what a dependency's public
# headers pull in (AD-2: transitive reach is not a manifest edge, but it is not
# a violation to include what a dependency's header already includes). This
# library links shape-cpu, the one place the shape family allows a dependency
# in this direction (AD-1).
EDGES_ALLOWED := cutil|security|compress|unicode|image|color|math|shape-geometry|shape-scene|shape-cpu

# no, for every library: nothing is exempt from check-libm (AD-22).
LIBM_EXEMPT := no

BUILD ?= release
# The version of this library. MINOR_VERSION carries the minor and the patch as
# one dotted string; the two are split out below for the places that need three
# separate integers.
MAJOR_VERSION := 0
MINOR_VERSION := 0.0
VERSION_MINOR_ONLY := $(word 1,$(subst ., ,$(MINOR_VERSION)))
VERSION_PATCH_ONLY := $(or $(word 2,$(subst ., ,$(MINOR_VERSION))),0)
# Substituted into the .pc file; an empty Version: field makes every
# pkg-config version constraint fail.
VERSION := $(MAJOR_VERSION).$(MINOR_VERSION)

# Names this build everywhere: the .pc file, the install directory, the soname
# and the symbol token. It defaults to the major version, so an ordinary build
# of 1.x is "-1" and two majors cannot be loaded into one process by mistake.
# Override it for a build that wants its own identity:  make BRANCH=-dev
BRANCH ?= -$(MAJOR_VERSION)

# What the library reports as its version. The branch is appended only when it
# is not the default, so an ordinary build says "1.2.3" and an overridden one
# says "1.2.3-dev". Computed before BUILD=debug rewrites BRANCH below.
ifeq ($(BRANCH),-$(MAJOR_VERSION))
VERSION_STRING := $(VERSION)
else
VERSION_STRING := $(VERSION)$(BRANCH)
endif

# If BUILD is debug, append -debug.
#
# "override" because BRANCH may have come from the command line, and a
# command-line variable otherwise wins over a plain assignment here: without it
# `make BRANCH=-dev BUILD=debug` produced a debug build carrying the release
# token, whose symbols collide with the release build's.
ifeq ($(BUILD),debug)
    override BRANCH := $(BRANCH)-debug
    override VERSION_STRING := $(VERSION_STRING)-debug
endif

# The optimisation level, decided here rather than written into CFLAGS.
#
# Two reasons this block is *here*, above the platform rewrite below, rather
# than next to CFLAGS where it is used. `BUILD := linux/$(BUILD)` further down
# is a plain assignment, so a command-line `BUILD=debug` overrides it and BUILD
# stays "debug", while an environment `BUILD=debug` does not and it becomes
# "linux/debug". Testing BUILD up here, before anything rewrites it, is true in
# both cases.
#
# Until 2026-09-23 this library compiled its release build at -O0 and its debug
# build at -O0 as well, because the debug block above renamed the artifact and
# changed nothing about how anything was compiled. So `make BUILD=debug`
# produced a differently-named copy of the release build, and the release build
# was never optimised. Neither was decided; the -O0 is older than the
# repository and was copied in from a project where the production build
# doubled as the debugging build.
ifeq ($(BUILD),debug)
OPT_CFLAGS := -O0
else
OPT_CFLAGS := -O2
endif

BASE_NAME := lib$(SUITE)-$(PROJECT)$(BRANCH).so
# The symbol namespace token, from BRANCH, so that the token inside every
# exported symbol is the same one that names the .pc file, the install directory
# and the shared library.
LIBVER_SYMBOL := $(shell echo "ghotiio_$(PROJECT)$(BRANCH)" | sed 's/[.-]/_/g')

BASE_NAME_PREFIX := lib$(SUITE)-$(PROJECT)$(BRANCH)
SO_NAME := $(BASE_NAME).$(MAJOR_VERSION)
STATIC_TARGET := $(BASE_NAME_PREFIX).a
ENV_VARS :=

# PC_INSTALL_PATH names where this project's own .pc file is installed.
# PKG_CONFIG_PATH is the environment's and is never assigned here: make exports
# an inherited variable with whatever value the makefile last gave it, so
# overwriting it handed every sub-make a different PKG_CONFIG_PATH from the
# parent's. The sub-make then derived different flags, found the flag stamp
# changed, and rebuilt everything - which check-rebuild reports as a settled
# tree that will not settle. It showed first under MSYS2, whose login shell
# exports PKG_CONFIG_PATH, and happens on Linux whenever the exported value is
# not exactly the install location. cutil made the same change.
PKG_CONFIG_PATH_ENV := $(PKG_CONFIG_PATH)

# `override` on each of those: BUILD may arrive on the command line, and a
# command-line variable beats a plain makefile assignment, so without it
# `make BUILD=debug` skips the rewrite and builds into ./build/debug --
# outside the platform tree, and a different tree from the one plain `make`
# uses. The platform segment exists to keep linux/mac/win builds apart.

# Detect OS
UNAME_S := $(shell uname -s)

ifeq ($(UNAME_S), Linux)
	OS_NAME := Linux
	LIB_EXTENSION := so
	OS_SPECIFIC_CXX_FLAGS := -shared
	OS_SPECIFIC_LIBRARY_NAME_FLAG := -Wl,-soname,$(SO_NAME)
	TARGET := $(SO_NAME).$(MINOR_VERSION)
	EXE_EXTENSION :=
	# Additional Linux-specific variables
	PC_INSTALL_PATH := /usr/local/share/pkgconfig
	INCLUDE_INSTALL_PATH := /usr/local/include
	LIB_INSTALL_PATH := /usr/local/lib
	PC_INCLUDE_DIR := $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)
	PC_LIB_DIR := $(LIB_INSTALL_PATH)/$(SUITE)
	override BUILD := linux/$(BUILD)

else ifeq ($(UNAME_S), Darwin)
	OS_NAME := Mac
	LIB_EXTENSION := dylib
	OS_SPECIFIC_CXX_FLAGS := -shared
	OS_SPECIFIC_LIBRARY_NAME_FLAG := -Wl,-install_name,$(BASE_NAME_PREFIX).dylib
	TARGET := $(BASE_NAME_PREFIX).dylib
	EXE_EXTENSION :=
	# Additional macOS-specific variables
	PC_INSTALL_PATH := /usr/local/share/pkgconfig
	INCLUDE_INSTALL_PATH := /usr/local/include
	LIB_INSTALL_PATH := /usr/local/lib
	PC_INCLUDE_DIR := $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)
	PC_LIB_DIR := $(LIB_INSTALL_PATH)/$(SUITE)
	override BUILD := mac/$(BUILD)

else ifeq ($(findstring MINGW32_NT,$(UNAME_S)),MINGW32_NT)  # 32-bit Windows
	OS_NAME := Windows
	LIB_EXTENSION := dll
	OS_SPECIFIC_CXX_FLAGS := -shared
	OS_SPECIFIC_LIBRARY_NAME_FLAG = -Wl,--out-implib,$(APP_DIR)/$(BASE_NAME_PREFIX).dll.a
	TARGET := $(BASE_NAME_PREFIX).dll
	EXE_EXTENSION := .exe
	# Additional Windows-specific variables
	# This is the path to the pkg-config files on MSYS2
	PC_INSTALL_PATH := /mingw32/lib/pkgconfig
	INCLUDE_INSTALL_PATH := /mingw32/include
	LIB_INSTALL_PATH := /mingw32/lib
	BIN_INSTALL_PATH := /mingw32/bin
	# Windows paths for .pc so gcc invoked by mingw can resolve -I/-L (cygpath for MSYS2)
	PC_INCLUDE_DIR = $(shell cygpath -m $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH))
	PC_LIB_DIR = $(shell cygpath -m $(LIB_INSTALL_PATH)/$(SUITE))
	override BUILD := win32/$(BUILD)

# TODO(windows): the Windows branches in this file were adapted from image's
# and have never been run, nor has GFNT_API's dllexport/dllimport switching.
else ifeq ($(findstring MINGW64_NT,$(UNAME_S)),MINGW64_NT)  # 64-bit Windows
	OS_NAME := Windows
	LIB_EXTENSION := dll
	OS_SPECIFIC_CXX_FLAGS := -shared
	OS_SPECIFIC_LIBRARY_NAME_FLAG = -Wl,--out-implib,$(APP_DIR)/$(BASE_NAME_PREFIX).dll.a
	TARGET := $(BASE_NAME_PREFIX).dll
	EXE_EXTENSION := .exe
	# Additional Windows-specific variables
	# This is the path to the pkg-config files on MSYS2
	PC_INSTALL_PATH := /mingw64/lib/pkgconfig
	INCLUDE_INSTALL_PATH := /mingw64/include
	LIB_INSTALL_PATH := /mingw64/lib
	BIN_INSTALL_PATH := /mingw64/bin
	# Windows paths for .pc so gcc invoked by mingw can resolve -I/-L (cygpath for MSYS2)
	PC_INCLUDE_DIR = $(shell cygpath -m $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH))
	PC_LIB_DIR = $(shell cygpath -m $(LIB_INSTALL_PATH)/$(SUITE))
	override BUILD := win64/$(BUILD)

else
    $(error Unsupported OS: $(UNAME_S))

endif

# ---------------------------------------------------------------------------
# Installation prefix
#
# Defaults to the system location chosen above. Override it to install
# somewhere else - the suite's bootstrap installs every library into a local
# prefix so that each build resolves its dependencies through pkg-config,
# exactly as a consumer would, rather than through a second code path that
# only in-tree builds exercise.
#
#     make install PREFIX=/path/to/prefix
# ---------------------------------------------------------------------------
ifdef PREFIX
INCLUDE_INSTALL_PATH := $(PREFIX)/include
LIB_INSTALL_PATH := $(PREFIX)/lib
BIN_INSTALL_PATH := $(PREFIX)/bin
PC_INSTALL_PATH := $(PREFIX)/share/pkgconfig
ifeq ($(OS_NAME), Windows)
PC_INCLUDE_DIR = $(shell cygpath -m $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH))
PC_LIB_DIR = $(shell cygpath -m $(LIB_INSTALL_PATH)/$(SUITE))
else
PC_INCLUDE_DIR := $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)
PC_LIB_DIR := $(LIB_INSTALL_PATH)/$(SUITE)
endif
# A non-system prefix has no /etc/ld.so.conf.d, and writing to it would need
# root anyway. Everything built here carries an rpath to the prefix instead.
LDCONF_INSTALL_PATH :=
endif

# Dependencies are looked up along the inherited PKG_CONFIG_PATH as well as the
# install location chosen above, so that exporting PKG_CONFIG_PATH works as the
# errors below say it does. The inherited value comes first: it is an explicit
# request for this build, where the install location may be only a default.
PKG_CONFIG_LOOKUP_PATH := $(if $(PKG_CONFIG_PATH_ENV),$(PKG_CONFIG_PATH_ENV):)$(PC_INSTALL_PATH)


CXX := g++
CC := cc
# On 32-bit x86 a double is computed in SSE, not in the x87 stack, whose 80-bit registers round a
# sum twice; tools/check-no-x87.sh fails when an object holds an x87 instruction.
# The compiler is asked what it builds for, not the machine it runs on: a cross
# compiler and `CC="gcc -m32"` on a 64-bit host need the flags too
# (tools/check-arch-flags.sh).
ARCH_FP_FLAGS := $(if $(shell $(CC) $(EXTRA_CFLAGS) -dM -E -x c /dev/null 2>/dev/null | grep -w __i386__),-msse2 -mfpmath=sse)

CXXFLAGS := -pedantic-errors -Wall -Wextra -Werror -Wno-error=unused-function -Wfatal-errors -ffp-contract=off -std=c++20 -O1 -g $(ARCH_FP_FLAGS) $(EXTRA_CXXFLAGS)
# -Wfloat-conversion is not in -Wall or -Wextra and catches what the
# sanitizer cannot: an *implicit* float-to-integer conversion, typically a
# double handed to an integer parameter, where no cast appears in the source
# at all and a grep for "(int32_t)" finds nothing. Ghoti.io Tang had exactly
# that - a float literal passed into a pool keyed by an unsigned integer, so
# 1.5 and 1.0 shared a key. The two instruments do not overlap: an explicit
# cast silences this warning and is caught at runtime by float-cast-overflow
# instead, and an implicit conversion of an in-range value is a wrong answer
# that no sanitizer reports. This library is clean under it today, so the
# flag costs nothing and fails the build the moment that stops being true.
# -Wstrict-aliasing=1 is a stronger level than the one -Wall turns on, and
# -fstrict-aliasing is what arms it. Both halves were measured here.
#
# No sanitizer reports a strict-aliasing violation. On a minimal pair gcc
# actually miscompiles - two stores through different pointer types, then a
# reload - ASan and UBSan built with this library's own flags ran the
# miscompiled answer at -O2 and -O3 and printed nothing, exit 0. So this
# compile-time check is the only instrument the suite has for the class, and
# the runtime gates are not a second opinion on it.
#
# -Wall's level 3 reported nothing here. Level 1 reported eleven type-punned
# stores in obj_load.c: `(void **)&obj->faces` and its siblings wrote a
# `void *` through an lvalue whose declared type was a struct pointer. The
# fix was to return the buffer and let the assignment convert it. Level 1 is
# the noisiest level and the library is clean under it, so it costs nothing
# and fails the build the moment that stops being true.
#
# -fstrict-aliasing is named explicitly because the warning is silent without
# it and gcc only enables it from -O2. Without this the check would be live in
# the release tree and *silently inert* in every other tree that CFLAGS
# reaches: the coverage tree, which appends its own -O0, `BUILD=debug`, and a
# sanitizer tree if it is ever pinned to -O1. Measured: the warning fires at
# `-O0 -fstrict-aliasing`, and not at `-O0` or at `-O1`, so an optimised tree
# is not automatically a checked one. Planting a violation was seen to fail
# all four trees CFLAGS reaches - release, asan, coverage and debug - and the
# last two are the -O0 ones, which is the evidence for that half.
#
# Dependencies keep their own major version. This library's major ABI is
# independent, so a version bump here does not imply matching dependency bumps.
# Override dependency package names only when building against a different
# dependency ABI:
#
#   make CUTIL_PC=ghoti.io-cutil-1 test
#
# 262 tests pass there at -O0.
#
# Naming the flag does turn the aliasing *assumption* on where gcc had it off,
# which is a real change and not only a warning: `gcc -Q --help=optimizers`
# reports -fstrict-aliasing disabled at -O0 and -O1 and enabled from -O2. On
# this library it buys the optimiser nothing - all 9 objects are
# instruction-identical with the flag and with -fno-strict-aliasing, at both
# -O0 and -O1. That zero is a real zero rather than a measurement that could
# not see: the same comparison at -O2 does report a difference in obj_load.o.
#
# Compare the *disassembly*, not the object file. Debug info records the
# command line, so the flag changes every object whether or not it changes
# any code. On these 9 objects at -O1, the three comparisons disagree:
#
#   whole-object md5 differ   9 of 9    <- the confound; means nothing
#   strip-debug md5 differ    0 of 9
#   objdump -d text differ    0 of 9    <- what the numbers above are
#
# So here this changes what is checked and not what is built. That is
# measured rather than given, and a library adding this flag runs the
# comparison on its own code instead of inheriting the result: the same
# measurement elsewhere in the suite found objects that do change at -O1.
#
# `-Wall` is not neutral here: it sets -Wstrict-aliasing to 3 on its own, and
# level 3 is silent on the plain type-punned dereference that level 1
# rejects. So a library at -O2 with `-Wall -Werror` and no level named has
# the aliasing *optimisation* armed and no warning behind it - which reads,
# from the flag list, exactly like a library that is covered.
#
# The level cannot be read off the flag list by eye. `gcc -Q --help=warnings`
# with the real flags is the direct read, and on gcc 14.2 the precedence is
# not "the last level named wins". Each row below was confirmed twice, by -Q
# and by compiling a planted `*(int *)f = 7` at -O2 and counting the
# diagnostic, with `=1` alone warning and `=0` alone silent as the controls:
#
#                                           -Q   warns on the plant
#   -Wall                                    3   no
#   -Wall -Wstrict-aliasing                  3   -     bare, no level
#   -Wall -Wstrict-aliasing=1                1   yes
#   -Wstrict-aliasing=1 -Wall                1   yes   order does not matter
#   -Wall -Wstrict-aliasing=1 ...=3          3   no    between two explicit
#                                                      levels, it does
#   -Wstrict-aliasing=1 -Wno-strict-aliasing 0   -
#
# An explicit level beats -Wall's implicit 3 from either side, so this line's
# ordering is not load-bearing. What does beat it is another explicit level
# later on the command line, and $(EXTRA_CFLAGS) is last: `make
# EXTRA_CFLAGS=-Wstrict-aliasing=3` disarms this with every flag still
# present. Measured here, all four trees - release, debug, ASan, and
# LIB_CFLAGS - report level 1.
#
# The fuzz tree does not read CFLAGS - it builds with clang on a command line
# of its own, at -O1 and with -w, so it reports nothing and is not a warning
# gate - and clang implements nothing for -Wstrict-aliasing in any case,
# accepting the option silently and reporting nothing where gcc reports one.
# FUZZ_SAN names -fstrict-aliasing separately so its codegen assumption is
# stated rather than inherited from a compiler default; see the comment there
# for why that is a no-op on clang and kept anyway.
CFLAGS := -pedantic-errors -Wall -Wextra -Werror -Wfloat-conversion -fstrict-aliasing -Wstrict-aliasing=1 -Wno-error=unused-function -Wfatal-errors -ffp-contract=off -std=c17 $(OPT_CFLAGS) -g $(ARCH_FP_FLAGS) $(EXTRA_CFLAGS)
# Library-specific compile flags (export symbols on Windows, PIC on Linux)
# GFNT_BUILD enables DLL export on Windows (checked by GFNT_API macro)
# GFNT_TEST_BUILD enables export of internal functions for testing (checked by GFNT_INTERNAL_API macro)
# No -DGFNT_TEST_BUILD: the shipped library exports its public API and nothing
# else. Tests reach the internals by linking the static archive, which a static
# link can do even for hidden symbols.
ifeq ($(OS_NAME), Windows)
# Everything built here but the library itself links the static archive, so
# the headers must not say dllimport to it: an archive has no __imp_ thunks.
# The library's own objects also get GFNT_BUILD, which the header tests first.
# See GFNT_API in macros.h.
CFLAGS += -DGFNT_STATIC
CXXFLAGS += -DGFNT_STATIC
endif
LIB_CFLAGS := $(CFLAGS) -fvisibility=hidden -DGFNT_BUILD $(EXTRA_CFLAGS)
LDFLAGS := -L /usr/lib -lstdc++ -lm $(EXTRA_LDFLAGS)
ifdef PREFIX
# So that a library, a test or an example finds its Ghoti.io dependencies in the
# prefix at run time without LD_LIBRARY_PATH.
LDFLAGS += -Wl,-rpath,$(LIB_INSTALL_PATH)/$(SUITE)
ifeq ($(OS_NAME), Windows)
# Windows has no rpath: a program finds its DLLs through PATH. Putting the
# prefix's bin/ on it for everything make runs is the equivalent, so that a
# test or an example finds its dependencies without the caller arranging it.
# Without this they die before main() with 0xC0000135 and make reports 127.
export PATH := $(BIN_INSTALL_PATH):$(PATH)
endif
endif

BUILD_DIR := ./build/$(BUILD)
OBJ_DIR := $(BUILD_DIR)/objects
FLAGS_STAMP := $(OBJ_DIR)/.flags
GEN_DIR := $(BUILD_DIR)/generated
APP_DIR := $(BUILD_DIR)/apps


# Add OS-specific flags
ifeq ($(UNAME_S), Linux)
	LIB_CFLAGS += -fPIC

else ifeq ($(UNAME_S), Darwin)

else ifeq ($(findstring MINGW32_NT,$(UNAME_S)),MINGW32_NT)  # 32-bit Windows

else ifeq ($(findstring MINGW64_NT,$(UNAME_S)),MINGW64_NT)  # 64-bit Windows

else
	$(error Unsupported OS: $(UNAME_S))

endif

# The standard include directories for the project.
INCLUDE := -I include/ -I $(GEN_DIR)/

# Goals that compile and link nothing.  A missing sibling library must not stop
# them: `make docs` needs doxygen and the tracked sources, not cutil, and it
# was failing at parse time - before doxygen was ever reached - on any machine
# where the suite is not installed.  Every other goal still gets the hard
# error below, which is the point of having no fallback.
DEPLESS_GOALS := docs docs-pdf clean fuzz-clean cloc help
ifeq ($(filter-out $(DEPLESS_GOALS),$(or $(MAKECMDGOALS),all)),)
SKIP_DEP_CHECK := 1
endif

# ghoti.io-cutil, for the allocator vtable, the growable array, and the
# overflow-checked size math. Found through pkg-config and nowhere else - the
# comment here used to say "fall back to a sibling checkout", which the error
# below has always contradicted. The name must carry $(BRANCH): cutil installs its
# .pc as ghoti.io-cutil-dev.pc, so asking for "ghoti.io-cutil" never matches.
CUTIL_PC ?= ghoti.io-cutil-0
CUTIL_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --cflags $(CUTIL_PC) 2>/dev/null)
CUTIL_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs $(CUTIL_PC) 2>/dev/null)
# An empty answer means pkg-config could not find it. There is no second
# resolution path to fall back to, so this is a hard error naming the fix.
ifeq ($(strip $(CUTIL_CFLAGS)),)
ifndef SKIP_DEP_CHECK
$(error ghoti.io-cutil was not found by pkg-config. Build and install the suite into a local prefix (the suite repository's install.sh does it, in dependency order), then pass the same PREFIX here - or point PKG_CONFIG_PATH at the directory holding its .pc file. There is deliberately no sibling-checkout fallback: a second resolution path that only in-tree builds exercise is one that silently rots.)
endif
endif
INCLUDE += $(CUTIL_CFLAGS)

# ghoti.io-compress, for the gzip a PCF or a PSF usually arrives in (RFC 1952),
# the per-table zlib of RFC 1950 that WOFF 1 uses, and the Brotli of RFC 7932 that
# WOFF 2 uses. Resolved exactly as cutil is, including the $(BRANCH) in the name
# and the absence of a fallback.
#
# It is the library's second dependency and the first one that is only needed by
# some formats. It is still unconditional: a `#ifdef GFNT_HAVE_COMPRESS` would
# make two libraries out of one name, and the arm nobody builds is the arm that
# does not compile (see documentation/development.md on unbuilt preprocessor
# branches).
COMPRESS_PC ?= ghoti.io-compress-0
COMPRESS_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --cflags $(COMPRESS_PC) 2>/dev/null)
COMPRESS_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs $(COMPRESS_PC) 2>/dev/null)
ifeq ($(strip $(COMPRESS_CFLAGS)),)
ifndef SKIP_DEP_CHECK
$(error ghoti.io-compress was not found by pkg-config. Build and install the suite into a local prefix (the suite repository's install.sh does it, in dependency order), then pass the same PREFIX here - or point PKG_CONFIG_PATH at the directory holding its .pc file. There is deliberately no sibling-checkout fallback, for the reason the cutil error above gives.)
endif
endif
INCLUDE += $(COMPRESS_CFLAGS)

# ghoti.io-security, for the SHA-256 a scene's font key is made from. compress
# needs it already, so naming it adds nothing to install or to link.
SECURITY_PC ?= ghoti.io-security-0
SECURITY_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --cflags $(SECURITY_PC) 2>/dev/null)
SECURITY_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs $(SECURITY_PC) 2>/dev/null)
ifeq ($(strip $(SECURITY_CFLAGS)),)
ifndef SKIP_DEP_CHECK
$(error ghoti.io-security was not found by pkg-config. Build and install the suite into a local prefix (the suite repository's install.sh does it, in dependency order), then pass the same PREFIX here - or point PKG_CONFIG_PATH at the directory holding its .pc file. There is deliberately no sibling-checkout fallback, for the reason the cutil error above gives.)
endif
endif
INCLUDE += $(SECURITY_CFLAGS)

# ghoti.io-unicode, for what a shaper asks of a codepoint and cannot ask of a
# font: its combining class, its canonical decomposition and composition, its
# joining type and group, its Indic categories. Resolved exactly as cutil and
# compress are, and unconditional for the reason compress's comment gives.
UNICODE_PC ?= ghoti.io-unicode-0
UNICODE_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --cflags $(UNICODE_PC) 2>/dev/null)
UNICODE_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs $(UNICODE_PC) 2>/dev/null)
ifeq ($(strip $(UNICODE_CFLAGS)),)
ifndef SKIP_DEP_CHECK
$(error ghoti.io-unicode was not found by pkg-config. Build and install the suite into a local prefix (the suite repository's install.sh does it, in dependency order), then pass the same PREFIX here - or point PKG_CONFIG_PATH at the directory holding its .pc file. There is deliberately no sibling-checkout fallback, for the reason the cutil error above gives.)
endif
endif
INCLUDE += $(UNICODE_CFLAGS)

# ghoti.io-image, for the PNG (and, in `sbix`, JPEG and TIFF) a color bitmap
# strike stores its glyphs as: `CBDT` formats 17 to 19 and `sbix`. This library
# reads the tables and finds a glyph's bytes; decoding them is image's work and is
# not written a second time here. Resolved exactly as the others are, and
# unconditional for the reason compress's comment gives. image does not depend on
# font, so the order in suite/libraries.txt has no cycle.
IMAGE_PC ?= ghoti.io-image-0
IMAGE_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --cflags $(IMAGE_PC) 2>/dev/null)
IMAGE_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs $(IMAGE_PC) 2>/dev/null)
ifeq ($(strip $(IMAGE_CFLAGS)),)
ifndef SKIP_DEP_CHECK
$(error ghoti.io-image was not found by pkg-config. Build and install the suite into a local prefix (the suite repository's install.sh does it, in dependency order), then pass the same PREFIX here - or point PKG_CONFIG_PATH at the directory holding its .pc file. There is deliberately no sibling-checkout fallback, for the reason the cutil error above gives.)
endif
endif
INCLUDE += $(IMAGE_CFLAGS)

# ghoti.io-shape-geometry and ghoti.io-shape-cpu, for the scan converter that
# lives in shape-cpu (story 9 of the shape family's first milestone; AD-1 is the
# one place a front end calls a sink): raster.c builds a shape-geometry device
# path from an outline and fills it with shape-cpu. Neither depends on font
# (suite/libraries.txt lists font after both), and the fill rule type is
# shape-geometry's. Resolved exactly as the others are.
# ghoti.io-math supplies the sine, cosine and tangent a color glyph's rotation
# and skew need (AD-22: the elementary functions come from math, never libm).
MATH_PC ?= ghoti.io-math-0
MATH_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --cflags $(MATH_PC) 2>/dev/null)
MATH_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs $(MATH_PC) 2>/dev/null)
ifeq ($(strip $(MATH_CFLAGS)),)
ifndef SKIP_DEP_CHECK
$(error ghoti.io-math was not found by pkg-config. Build and install the suite into a local prefix (the suite repository's install.sh does it, in dependency order), then pass the same PREFIX here - or point MATH_PC at the module name.)
endif
endif
INCLUDE += $(MATH_CFLAGS)

SHAPE_GEOMETRY_PC ?= ghoti.io-shape-geometry-0
SHAPE_GEOMETRY_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --cflags $(SHAPE_GEOMETRY_PC) 2>/dev/null)
SHAPE_GEOMETRY_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs $(SHAPE_GEOMETRY_PC) 2>/dev/null)
ifeq ($(strip $(SHAPE_GEOMETRY_CFLAGS)),)
ifndef SKIP_DEP_CHECK
$(error ghoti.io-shape-geometry was not found by pkg-config. Build and install the suite into a local prefix (the suite repository's install.sh does it, in dependency order), then pass the same PREFIX here - or point PKG_CONFIG_PATH at the directory holding its .pc file. There is deliberately no sibling-checkout fallback, for the reason the cutil error above gives.)
endif
endif
INCLUDE += $(SHAPE_GEOMETRY_CFLAGS)

SHAPE_CPU_PC ?= ghoti.io-shape-cpu-0
SHAPE_CPU_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --cflags $(SHAPE_CPU_PC) 2>/dev/null)
SHAPE_CPU_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs $(SHAPE_CPU_PC) 2>/dev/null)
ifeq ($(strip $(SHAPE_CPU_CFLAGS)),)
ifndef SKIP_DEP_CHECK
$(error ghoti.io-shape-cpu was not found by pkg-config. Build and install the suite into a local prefix (the suite repository's install.sh does it, in dependency order), then pass the same PREFIX here - or point PKG_CONFIG_PATH at the directory holding its .pc file. There is deliberately no sibling-checkout fallback, for the reason the cutil error above gives.)
endif
endif
INCLUDE += $(SHAPE_CPU_CFLAGS)

# ghoti.io-shape-scene, for the glyph path provider (story 14b of the shape
# family's first milestone; AD-5): src/scene/ binds a face to a scene's face
# resource through shape-scene's float-free seam, glyph_provider.h. shape-scene
# does not depend on font (AD-2), and suite/libraries.txt lists it before.
SHAPE_SCENE_PC ?= ghoti.io-shape-scene-0
SHAPE_SCENE_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --cflags $(SHAPE_SCENE_PC) 2>/dev/null)
SHAPE_SCENE_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs $(SHAPE_SCENE_PC) 2>/dev/null)
ifeq ($(strip $(SHAPE_SCENE_CFLAGS)),)
ifndef SKIP_DEP_CHECK
$(error ghoti.io-shape-scene was not found by pkg-config. Build and install the suite into a local prefix (the suite repository's install.sh does it, in dependency order), then pass the same PREFIX here - or point PKG_CONFIG_PATH at the directory holding its .pc file. There is deliberately no sibling-checkout fallback, for the reason the cutil error above gives.)
endif
endif
INCLUDE += $(SHAPE_SCENE_CFLAGS)

# Every dependency's link flags, in one variable, so that a link line names one
# thing and a third dependency is one edit rather than nine. The flag stamps
# record `$(DEP_LIBS)` for the same reason: `make check-stamps` requires every
# variable a guarded recipe expands to appear in its stamp, and a rename that
# reached the recipes and not the stamps would leave objects scoring the previous
# build's flags.

DEP_LIBS := $(CUTIL_LIBS) $(SECURITY_LIBS) $(COMPRESS_LIBS) $(UNICODE_LIBS) $(IMAGE_LIBS) $(MATH_LIBS) $(SHAPE_CPU_LIBS) $(SHAPE_SCENE_LIBS) $(SHAPE_GEOMETRY_LIBS)

# Automatically collect all .c source files under the src directory.
SOURCES := $(shell find src -type f -name '*.c')

# Convert each source file path to an object file path.
LIBOBJECTS := $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(SOURCES))

TESTFLAGS := `PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs --cflags gtest`

# The checks `make test` runs besides the tests themselves. Named in a
# variable so that a build which cannot satisfy them can clear it: the
# coverage target does, because --coverage links the gcov runtime, whose
# mangle_path check-symbols is right to reject in a shipping library and
# wrong to reject in an instrumented one. Spelled as text's TEST_GATES is.
TEST_GATES ?= check-symbols check-layering check-aliasing check-stamps \
	check-reader check-seeds \
	check-float-free check-scene-hash check-scene-example fuzz-replay \
	check-arch-flags check-fp-contract check-edges check-libm check-no-x87 check-gates \
	check-sanitizer-build

# Valgrind flags (exclude "still reachable" as it's not a leak)
# --suppressions: see tests/valgrind.supp. It holds allocations that are
# demonstrably glibc's rather than ours, each with the evidence that its
# frames are narrow enough not to hide a leak of our own.
VALGRIND_FLAGS := --leak-check=full --show-leak-kinds=definite,indirect,possible --track-origins=yes --error-exitcode=1 --suppressions=tests/valgrind.supp

####################################################################
# Test discovery
####################################################################

# Optional shared test helper (if present).
TEST_HELPER_SRC := $(wildcard tests/test_helpers.cpp)
TEST_HELPER_OBJ := $(patsubst tests/%.cpp,$(OBJ_DIR)/tests/%.o,$(TEST_HELPER_SRC))

# The static archive, not -l: a static link resolves hidden symbols, so the
# tests can exercise internals the shared library does not export.
# --whole-archive because anything registering itself from a constructor is
# otherwise dropped - a plain archive link only pulls in object files that
# something references by name.
FONTLIBRARY := -Wl,--whole-archive $(APP_DIR)/$(STATIC_TARGET) -Wl,--no-whole-archive $(DEP_LIBS)

# Windows has no fopencookie, so FailingSink (tests/test_helpers.h) serves its
# failures from wrappers around the calls the library writes through instead of
# from the stream. MinGW's headers make fprintf an inline function that calls
# __mingw_vfprintf, and the compiler makes fwrite of an fputs.
ifeq ($(OS_NAME), Windows)
TEST_LDFLAGS := -Wl,--wrap=__mingw_vfprintf,--wrap=fputc,--wrap=fwrite
else
TEST_LDFLAGS :=
endif

# Discover test sources and compute an executable name for each, as
# "path|name" pairs. test_foo.cpp -> testFoo.
TEST_PAIRS := $(shell find tests -type f -name 'test_*.cpp' 2>/dev/null | sort | grep -v test_helpers | while read f; do \
	echo "$$f|$$(basename "$$f" .cpp | sed 's/test_/test/; s/^test\([a-z]\)/test\U\1/')"; done)
TEST_SOURCES := $(foreach pair,$(TEST_PAIRS),$(word 1,$(subst |, ,$(pair))))
TEST_NAMES := $(foreach pair,$(TEST_PAIRS),$(word 2,$(subst |, ,$(pair))))
TEST_EXECUTABLES := $(addprefix $(APP_DIR)/,$(addsuffix $(EXE_EXTENSION),$(TEST_NAMES)))

# Automatically collect all example .c files.
EXAMPLE_SOURCES := $(shell find examples -type f -name '*.c' 2>/dev/null)
EXAMPLES := $(patsubst examples/%.c,$(APP_DIR)/examples/%$(EXE_EXTENSION),$(EXAMPLE_SOURCES))

# Where the test fixtures live. Tests run from build/.../apps, so the path is
# baked in at compile time.
FONT_ROOT := $(CURDIR)
TEST_DATA := $(CURDIR)/tests/data

all: $(APP_DIR)/$(TARGET) $(APP_DIR)/$(STATIC_TARGET) ## Build shared + static libraries

####################################################################
# Dependency Inclusion
####################################################################

TEST_DEPFILES := $(foreach pair,$(TEST_PAIRS),$(OBJ_DIR)/tests/$(basename $(notdir $(word 1,$(subst |, ,$(pair))))).d)
# The ASan tree needs these as much as the release tree does, and did not
# have them. A header change therefore left its objects stale: adding a
# field to GFNT_Limits and running `make test-asan` reported
# "AddressSanitizer: unknown-crash ... in gfnt_limits_default", which reads
# as a defect in the library and was a struct written by new code into a
# buffer sized by old code. A clean rebuild passed. That failure mode is
# worse than a stale result, because the report names a source line and
# accuses working code.
DEPFILES := $(LIBOBJECTS:.o=.d) $(TEST_HELPER_OBJ:.o=.d) $(TEST_DEPFILES)
-include $(DEPFILES)

####################################################################
# Object Files
####################################################################

####################################################################
# Generated version header
####################################################################

LIBVER_GEN := $(GEN_DIR)/ghoti.io/$(PROJECT)/libver_gen.h
# EVERY rule that compiles a translation unit carries `| $(LIBVER_GEN)`, not
# just the release library's. Each one reaches this generated header -
# macros.h includes namespace.h includes libver.h includes libver_gen.h - so
# a rule without it works only on a tree where something else already
# generated the file. That is the worst shape a build defect takes: it passes
# for everyone who has built before and fails for everyone who has not, and
# under -j it is a race rather than a clean failure.
#
# Copying a Makefile copies its defects, and this is one: the release rule had it and
# the ASan, fuzz and test rules did not, so `make test` passed on any warm
# tree while `make clean && make test-asan` failed on all of them.

# libver_gen.h is regenerated on every build and rewritten only when its content
# changes, so a variable given on the command line - make MAJOR_VERSION=2, or
# make BRANCH=-dev - takes effect. Keying the rule on the Makefile's timestamp
# alone left the previous token and version baked into the build, and nothing
# said so.
.PHONY: force-libver
force-libver:

$(LIBVER_GEN): force-libver
	@if [ -z "$(LIBVER_SYMBOL)" ]; then \
		printf "### LIBVER_SYMBOL is empty ###\n" >&2; \
		printf "Every exported symbol would lose its version namespace.\n" >&2; \
		exit 1; \
	fi
	@mkdir -p $(@D)
	@printf '%s\n' \
		'// Generated by the Makefile. Do not edit.' \
		'#ifndef GHOTI_IO_GFNT_LIBVER_GEN_H' \
		'#define GHOTI_IO_GFNT_LIBVER_GEN_H' \
		'' \
		'/** The symbol namespace for this build, from the Makefile'"'"'s BRANCH. */' \
		'#define GHOTIIO_FONT_NAME $(LIBVER_SYMBOL)' \
		'' \
		'/** Human-readable version of this build. */' \
		'#define GHOTIIO_FONT_VERSION "$(VERSION_STRING)"' \
		'' \
		'/** The same version as three integers. */' \
		'#define GHOTIIO_FONT_VERSION_MAJOR $(MAJOR_VERSION)' \
		'#define GHOTIIO_FONT_VERSION_MINOR $(VERSION_MINOR_ONLY)' \
		'#define GHOTIIO_FONT_VERSION_PATCH $(VERSION_PATCH_ONLY)' \
		'' \
		'#endif // GHOTI_IO_GFNT_LIBVER_GEN_H' > $@.tmp
	@if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv $@.tmp $@; fi

$(OBJ_DIR)/%.o: src/%.c $(FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling $@ ###\n"
	@mkdir -p $(@D)
	$(CC) $(LIB_CFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@

####################################################################
# Shared Library
####################################################################

# The shared object records only the libraries it uses. Nothing in the library
# references a libm symbol (AD-22), so it does not link `-lm` (the tests and the
# examples keep it, through LDFLAGS: they are not the library), and as-needed,
# which has to come before the libraries it applies to, also stops the C++ driver's
# own `-lstdc++ -lm` from being recorded for code that calls neither.
ifeq ($(OS_NAME), Linux)
LIB_AS_NEEDED := -Wl,--as-needed
else
LIB_AS_NEEDED :=
endif

$(APP_DIR)/$(TARGET): $(LIBOBJECTS)
	@printf "\n### Compiling Font Library ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(LIB_AS_NEEDED) $(filter-out -lm,$(LDFLAGS)) $(DEP_LIBS) $(OS_SPECIFIC_LIBRARY_NAME_FLAG)

ifeq ($(OS_NAME), Linux)
	@ln -f -s $(TARGET) $(APP_DIR)/$(SO_NAME)
	@ln -f -s $(SO_NAME) $(APP_DIR)/$(BASE_NAME)
endif

####################################################################
# Static Library
####################################################################

$(APP_DIR)/$(STATIC_TARGET): $(LIBOBJECTS)
	@printf "\n### Archiving Static Font Library ###\n"
	@mkdir -p $(@D)
	@rm -f $@
	ar rcs $@ $^

####################################################################
# Unit Tests
####################################################################

ifneq ($(TEST_HELPER_SRC),)
$(TEST_HELPER_OBJ): $(TEST_HELPER_SRC) $(FLAGS_STAMP)
	@printf "\n### Compiling Test Helper ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@
endif

# Test sources live in tests/ and tests/unit/; the object name comes from the
# basename either way, so the executable name matches.
$(OBJ_DIR)/tests/%.o: tests/%.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling Test: $* ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -Itests -DGFNT_TEST_DATA=\"$(TEST_DATA)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(OBJ_DIR)/tests/%.o: tests/unit/%.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling Test: $* ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -Itests -DGFNT_TEST_DATA=\"$(TEST_DATA)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

# Build rule for one test executable. $1 = source path, $2 = executable name.
# Tests compile to .o first and link separately, so a library change relinks
# without recompiling every test.
#
# The archive is a normal prerequisite because that is what the link line
# uses, and a change to the library therefore relinks the tests. Naming only
# the shared library here - which is what this rule used to do - left nothing
# in the chain that builds the archive, so `make test` failed outright on a
# clean tree and raced under -j. The .so is order-only: it is not linked, but
# check-symbols and the test run both want it built.
define test-executable-rule
TEST_OBJ_$1 := $(OBJ_DIR)/tests/$(basename $(notdir $1)).o

$(APP_DIR)/$2$(EXE_EXTENSION): $$(TEST_OBJ_$1) $(TEST_HELPER_OBJ) \
		$(APP_DIR)/$(STATIC_TARGET) | $(APP_DIR)/$(TARGET)
	@printf "\n### Linking Test: $2 ###\n"
	@mkdir -p $$(@D)
	$(CXX) $(CXXFLAGS) -o $$@ $$(TEST_OBJ_$1) $(TEST_HELPER_OBJ) $(LDFLAGS) $(TEST_LDFLAGS) $(FONTLIBRARY) $(DEP_LIBS) $(TESTFLAGS)
endef

$(foreach pair,$(TEST_PAIRS),\
	$(eval $(call test-executable-rule,$(word 1,$(subst |, ,$(pair))),$(word 2,$(subst |, ,$(pair))))))

####################################################################
# Examples
####################################################################

# Links the archive, so it depends on the archive; see test-executable-rule.
$(APP_DIR)/examples/%$(EXE_EXTENSION): examples/%.c $(APP_DIR)/$(STATIC_TARGET) \
		$(FLAGS_STAMP) | $(APP_DIR)/$(TARGET)
	@printf "\n### Compiling Example: $* ###\n"
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(INCLUDE) -o $@ $< $(LDFLAGS) $(FONTLIBRARY) $(DEP_LIBS) -lm

####################################################################
# Commands
####################################################################

# General commands
.PHONY: check-oracle-afm
.PHONY: clean cloc docs docs-pdf examples coverage check-symbols check-layering check-stamps check-aliasing check-reader
.PHONY: check-seeds check-fp-contract check-edges check-libm check-no-x87 check-gates
# Release build commands
.PHONY: all install test test-quiet test-asan test-valgrind test-valgrind-quiet test-watch uninstall watch check-sanitizer-build
# Debug build commands
.PHONY: all-debug install-debug test-debug test-valgrind-debug test-watch-debug uninstall-debug watch-debug
# Fuzz commands
.PHONY: fuzz-hint fuzz-run-hint
.PHONY: fuzz-instance fuzz-run-instance fuzz-face fuzz-run-face fuzz-afm fuzz-run-afm
.PHONY: fuzz fuzz-clean fuzz-sfnt fuzz-cmap fuzz-glyf fuzz-raster
.PHONY: fuzz-gvar fuzz-variation fuzz-run-gvar fuzz-run-variation
.PHONY: fuzz-cff2 fuzz-run-cff2 fuzz-metvar fuzz-run-metvar fuzz-vartables fuzz-run-vartables
.PHONY: fuzz-shape fuzz-run-shape fuzz-subset fuzz-run-subset fuzz-fontset fuzz-run-fontset fuzz-scan fuzz-run-scan fuzz-svg fuzz-run-svg
.PHONY: fuzz-cff fuzz-charstring
.PHONY: fuzz-run-sfnt fuzz-run-cmap fuzz-run-glyf fuzz-run-raster
.PHONY: fuzz-run-cff fuzz-run-charstring fuzz-run-type1
# Oracle commands
.PHONY: oracle-build oracle-version oracle-corpus oracle-corpus-clean
.PHONY: check-oracle check-oracle-ttx check-oracle-cmap check-oracle-cmap-exhaustive
.PHONY: check-hint-cff-mutations check-oracle-hint-variable check-oracle-hint-batteries check-hint check-hint-mutations check-oracle-tt-decode check-oracle-hint check-oracle-hint-cff check-oracle-autohint check-autohint-mutations check-oracle-hint-probe check-hint-point-mutations check-oracle-subset check-oracle-subset-rename check-oracle-instances check-oracle-color check-oracle-colr-scene check-oracle-color-extents check-oracle-subset-color check-oracle-subset-math check-oracle-math check-oracle-rtlm check-oracle-strike-images check-oracle-svg check-oracle-subset-strikes check-oracle-woff2 check-oracle-woff2-real check-oracle-woff2-write check-oracle-bitmap-write check-oracle-type1-write check-oracle-collection-write
.PHONY: check-oracle-placement
.PHONY: check-oracle-glyf check-oracle-glyf-exhaustive check-oracle-hb check-oracle-gsub check-oracle-gpos check-oracle-would check-oracle-morx check-oracle-norm check-oracle-fallback check-oracle-uvs
.PHONY: check-oracle-var check-oracle-var-exhaustive check-oracle-metrics
.PHONY: check-oracle-cff check-oracle-cff-exhaustive

.PHONY: check-oracle-bitmap check-oracle-bitmap-exhaustive check-oracle-eblc
# Fixture commands
.PHONY: fixtures fixtures-list check-fixtures
# Generated vectors
.PHONY: gen-vectors check-vectors
.PHONY: golden check-golden check-raster-mutations check-float-free check-scene-mutations check-colr-mutations check-placement-mutations check-scene-hash scene-hash
.PHONY: check-scene-example scene-example fuzz-replay fuzz-scene fuzz-run-scene

watch: ## Watch the file directory for changes and compile the target
	@while true; do \
		make --no-print-directory all; \
		printf "\033[0;32m\n"; \
		printf "#########################\n"; \
		printf "# Waiting for changes.. #\n"; \
		printf "#########################\n"; \
		printf "\033[0m\n"; \
		inotifywait -qr -e modify -e create -e delete -e move src include tests Makefile --exclude '/\.'; \
		done

test-watch: ## Watch the file directory for changes and run the unit tests
	@while true; do \
		make --no-print-directory all; \
		make --no-print-directory test; \
		printf "\033[0;32m\n"; \
		printf "#########################\n"; \
		printf "# Waiting for changes.. #\n"; \
		printf "#########################\n"; \
		printf "\033[0m\n"; \
		inotifywait -qr -e modify -e create -e delete -e move src include tests Makefile --exclude '/\.'; \
		done

examples: ## Build all examples
examples: $(APP_DIR)/$(TARGET) $(EXAMPLES)
	@printf "\033[0;32m\n"
	@printf "############################\n"
	@printf "### Examples built       ###\n"
	@printf "############################\n"
	@printf "\033[0m\n"
	@printf "Examples are available in: $(APP_DIR)/examples/\n"
	@printf "\n"
	@printf "\033[0;33mTo run examples:\033[0m\n"
ifeq ($(OS_NAME), Linux)
	@printf "  Linux: Set LD_LIBRARY_PATH to include the library directory:\n"
	@printf "    export LD_LIBRARY_PATH=\"$(TEST_LD_PATH)\"\n"
	@printf "    $(APP_DIR)/examples/<example>\n"
else ifeq ($(OS_NAME), Mac)
	@printf "  macOS: Set DYLD_LIBRARY_PATH to include the library directory:\n"
	@printf "    export DYLD_LIBRARY_PATH=\"$(TEST_LD_PATH)\"\n"
	@printf "    $(APP_DIR)/examples/<example>\n"
else ifeq ($(OS_NAME), Windows)
	@printf "  Windows (MSYS2): The DLL must be in the same directory or in PATH.\n"
	@printf "    cd $(APP_DIR) && ./examples/<example>$(EXE_EXTENSION)\n"
endif
	@printf "\n"

# So the tests can load the font library and its dependency on cutil. cutil's
# build tree has no release/debug component, so only the leading OS component
# of BUILD applies to it.
TEST_LD_PATH := $(APP_DIR):$(LIB_INSTALL_PATH)/$(SUITE)

####################################################################
# Symbol namespace check
####################################################################

check-aliasing: ## Fail if the strict-aliasing warning is not actually armed
# CFLAGS names -fstrict-aliasing and -Wstrict-aliasing=1, and neither spelling
# tells you the level that results. -Wall sets the level to 3 on its own, an
# explicit level beats it from either side, and a later explicit level beats
# that - so the resolved level depends on the whole command line, and
# $(EXTRA_CFLAGS) sits at the end of it. `make EXTRA_CFLAGS=-Wstrict-aliasing=3`
# builds this library with the aliasing optimisation armed and the warning
# silent, every flag still present and every comment about them still true.
# The CFLAGS comment has the measured precedence table.
#
# So ask the compiler instead of the flag list: compile a violation with the
# real $(CFLAGS) and require the diagnostic. That reads the level the command
# line resolves to, which no review of the spelling can do. The design is
# chron's.
#
# The probe pins the level at exactly 1. Measured on it: level 1 reports it,
# and levels 0, 2 and 3 are all silent.
#
# ---- Do not simplify the probe. Its shape is what makes it discriminating.
#
# Diagnostics at -O2, counted across five violation shapes:
#
#                                                      L0  L1  L2  L3
#   cast of a pointer PARAMETER      <- this probe       0   1   0   0
#   struct-to-struct cast of a parameter                 0   1   0   0
#   a void * stored through a typed lvalue               0   1   1   0
#   *(int *)&local, *(long *)&s->member                  0   2   2   2
#   laundered through a `void * v = p` variable          0   0   0   0
#
# Written the obvious way, `*(int *)&local`, this gate would pass with the
# warning at level 3 and certify nothing - row four is reported at every
# level from 1 up. A later tidy-up that "simplifies" the probe therefore
# silently removes the only thing it measures. chron hit this as
# a live near-miss in its own control. Measured here rather than argued:
# with the probe rewritten as `*(int *)&l`, `make
# EXTRA_CFLAGS=-Wstrict-aliasing=3 check-aliasing` exits 0 - the one case the
# gate exists to catch, passing green.
#
# Two axes decide those rows, and they matter if this library ever moves off
# level 1. Isolated pairwise at -O2:
#
#                                              L0  L1  L2  L3
#   *(int *)&g          known object, direct    0   1   1   1
#   int * p = (int *)&g known object, via var   0   1   1   0
#   *(int *)d           PARAMETER, direct       0   1   0   0
#   int * p = (int *)d  parameter, via var      0   1   0   0   <- this probe
#
# Taking the address of an object the compiler can see is what level 2 needs;
# routing the cast through a separate pointer variable is what defeats level
# 3. It is not about storage class - a local is a known object too.
#
# So this probe certifies level 1 and **would be vacuous at level 2**: green,
# asserting nothing. A gate meant to certify "1 or 2, but not 3" needs the
# second row - a known object through a variable. The first row is no use as a
# probe at all, since it fires at every level from 1 up. Change the probe if
# the level ever changes, or the gate silently stops measuring. Axes isolated
# in chron and image, reproduced here.
#
# Two further limits bound what a green run may be said to mean.
# Level 3 is not blind in general - it catches row four - so this library's
# seven-of-nine sibling libraries sitting at 3 are not uninstrumented, they
# are blind to rows one to three. Row three is the shape obj_load.c actually
# had, eleven times. And nothing catches row five at any level, including 1:
# a clean run here is not evidence about punning laundered through a void *
# variable, which is the spelling real code reaches for most readily.
# Enumerated in chron, reproduced here.
#
# So a silent probe has three different causes and they want opposite fixes,
# which is why the failure branch *measures* the cause rather than naming the
# likeliest one. A gate whose diagnosis is one step off sends the next reader
# after something that is not wrong, and they will trust it because the gate
# was right to fire - chron's earlier version blamed a regression that had not
# happened, and this one's first version told a clang user their level was
# wrong when it was 1 and correct:
#
#   $(CC) reports no level at all   a compiler that accepts the option and
#                                   implements nothing. clang does this, so
#                                   under clang there is no instrument here -
#                                   and no sanitizer covers the class either.
#   $(CC) reports 0, 2 or 3         the level is wrong; the flags are present.
#                                   3 is also what -Wall implies, so it is an
#                                   override or a removal and this cannot say
#                                   which - it says so rather than guessing.
#   $(CC) reports 1                 the level is right and it still did not
#                                   fire, which nothing here explains. Suspect
#                                   the probe or the compiler, not CFLAGS.
#
# Reading the level needs its own guard: an empty answer is not a level. clang
# exits 1 and prints nothing, and a flag string gcc rejects produces the same
# empty output from a zero-length variable - so the exit status and a
# non-empty level are both checked before the number is believed. That trap
# is chron's, hit twice in one hour from opposite directions.
#
# The clean file is the control and it does two jobs. It must compile *and* be
# silent: if both files failed for an unrelated reason - a bad -I, a missing
# header - the probe's grep would find nothing, and a gate that only asked
# "no diagnostic on the clean one" would pass while measuring nothing.
	@mkdir -p $(BUILD_DIR)
	@printf 'int gfnt_alias_probe(float * f);\nint gfnt_alias_probe(float * f) { int * i = (int *)f; *i = 7; return *i; }\n' > $(BUILD_DIR)/alias_probe.c
	@printf 'int gfnt_alias_clean(int * i);\nint gfnt_alias_clean(int * i) { *i = 7; return *i; }\n' > $(BUILD_DIR)/alias_clean.c
	@probe=$$($(CC) $(CFLAGS) -Wno-error -c $(BUILD_DIR)/alias_probe.c -o $(BUILD_DIR)/alias_probe.o 2>&1); \
	ctl=$$($(CC) $(CFLAGS) -Wno-error -c $(BUILD_DIR)/alias_clean.c -o $(BUILD_DIR)/alias_clean.o 2>&1); ctlrc=$$?; \
	if [ $$ctlrc -ne 0 ]; then \
		printf '\033[0;31mcheck-aliasing: the control file did not compile, so this gate is measuring nothing:\033[0m\n%s\n' "$$ctl" >&2; \
		exit 1; \
	fi; \
	if printf '%s' "$$ctl" | grep -q 'strict-aliasing'; then \
		printf '\033[0;31mcheck-aliasing: the control file drew a strict-aliasing diagnostic, so the probe proves nothing:\033[0m\n%s\n' "$$ctl" >&2; \
		exit 1; \
	fi; \
	if printf '%s' "$$probe" | grep -q 'strict-aliasing'; then \
		printf 'check-aliasing: the planted violation is reported; the warning is armed at the level CFLAGS resolves to\n'; \
		exit 0; \
	fi; \
	qout=$$($(CC) -Q --help=warnings $(CFLAGS) 2>/dev/null); qrc=$$?; \
	level=$$(printf '%s' "$$qout" | awk '/-Wstrict-aliasing=</{print $$2}'); \
	if [ $$qrc -ne 0 ] || [ -z "$$level" ]; then \
		printf '\033[0;31mcheck-aliasing: the planted violation drew no diagnostic, and $(CC) reports no -Wstrict-aliasing level at all. That is a compiler which accepts the option and implements nothing - clang does exactly this - so the flags are intact and there is no aliasing instrument behind them. No sanitizer covers this class at any -O, so under this compiler the library has none.\033[0m\n' >&2; \
	elif [ "$$level" = 1 ]; then \
		printf '\033[0;31mcheck-aliasing: $(CC) reports -Wstrict-aliasing=1 and the planted violation still drew no diagnostic. The level is right and the warning did not fire, which neither the flags nor the level explains - suspect the probe or the compiler version before touching CFLAGS.\033[0m\n' >&2; \
	else \
		printf '\033[0;31mcheck-aliasing: CFLAGS resolves to -Wstrict-aliasing=%s, and only level 1 reports the planted store - 0, 2 and 3 are all silent on it. The level is wrong; the flags are not missing. Note that 3 is also what -Wall implies, so it means either an explicit override later on the command line or ALIASING flags that stopped being passed, and this cannot tell which.\033[0m\n' "$$level" >&2; \
	fi; \
	exit 1
####################################################################
# The shape family's gates (AD-2, AD-17, AD-22). tools/check-gates.sh
# plants a violation for each and requires the gate to fail on it.
####################################################################

check-fp-contract: ## Fail if a compile-flag set lacks -ffp-contract=off (a fused multiply-add changes bits)
	@tools/check-fp-contract.sh

.PHONY: check-arch-flags print-arch-fp-flags
print-arch-fp-flags:
	@echo '$(ARCH_FP_FLAGS)'

check-arch-flags: ## Fail unless the SSE flags follow the compiler's target, not the build machine
	@CC='$(CC)' EXTRA_CFLAGS='$(EXTRA_CFLAGS)' MAKE='$(MAKE_COMMAND)' tools/check-arch-flags.sh

check-edges: $(APP_DIR)/$(TARGET) ## Fail on an #include or NEEDED edge outside EDGES_ALLOWED (AD-2)
	@tools/check-edges.sh --allowed '$(EDGES_ALLOWED)' --self $(PROJECT) --includes .
	@tools/check-edges.sh --allowed '$(EDGES_ALLOWED)' --self $(PROJECT) --links $(APP_DIR)

check-libm: $(APP_DIR)/$(TARGET) $(APP_DIR)/$(STATIC_TARGET) ## Fail if any libm function is referenced or defined (AD-22)
	@tools/check-libm.sh $(APP_DIR)/$(TARGET) $(APP_DIR)/$(STATIC_TARGET)

check-no-x87: $(APP_DIR)/$(STATIC_TARGET) ## Fail if an x86 object holds an x87 instruction (AD-17)
	@tools/check-no-x87.sh $(APP_DIR)/$(STATIC_TARGET)

check-gates: ## Prove each gate fails on its planted violation and passes its control
	@CC='$(CC)' GATE_PROJECT='$(PROJECT)' GATE_ALLOWED='$(EDGES_ALLOWED)' GATE_LIBM_EXEMPT='$(LIBM_EXEMPT)' tools/check-gates.sh

check-stamps: ## Fail if a compile rule names no flags stamp, or a stamp omits a variable its rules expand
# Each build tree keeps a .flags file holding the flag string it was built
# with, and the object rules depend on it, so a flag change - including one
# that arrives on the command line and touches no file - moves an mtime and
# forces a rebuild. That only works if the stamp records the variables the
# recipes actually expand, and if every compile rule names a stamp at all.
# tools/check-stamps.py is the flag-stamp half of model's check-lists.py,
# which is generic; the rest of that script is model's own lists.
	@python3 tools/check-stamps.py

check-seeds: ## Fail if a fuzz seed is named so that .gitignore swallows it
# tests/fuzz/corpus/.gitignore excludes everything and re-admits `*.seed`, so
# that libFuzzer's own findings - which it writes into the same directories -
# are not committed while the seeds are. A seed named any other way is ignored
# **silently**: it works for whoever wrote it, because it is in their working
# tree, and does not exist for anybody else.
#
# That happened. Three EBLC seeds were added as `seed-<fixture>.ttf` over two
# commits, a note recorded that half a million runs over them were clean, and
# none of the three was ever in the repository - so a fresh clone fuzzed the
# strike parser only by mutating a PCF into an sfnt, which is to say never.
#
# The predicate is the spelling, because the spelling is what was wrong: a file
# under a corpus directory whose name begins with `seed` is a seed somebody
# meant to commit and named so that it could not be.
	@bad=$$(find tests/fuzz/corpus -type f -name 'seed*' 2>/dev/null); \
	if [ -n "$$bad" ]; then \
		printf "check-seeds: these are seeds named so that .gitignore hides them;\n"; \
		printf "  the committed spelling is <name>.seed:\n"; \
		printf "    %s\n" $$bad; \
		exit 1; \
	fi; \
	if ! git rev-parse --is-inside-work-tree >/dev/null 2>&1; then \
		printf "check-seeds: skipped tracked-count check (no Git work tree)\n"; \
		exit 0; \
	fi; \
	tracked=$$(git ls-files 'tests/fuzz/corpus/*.seed' | wc -l); \
	if [ "$$tracked" -lt 20 ]; then \
		printf "check-seeds: only %s seed(s) are tracked, which is fewer than any\n" "$$tracked"; \
		printf "  harness here has ever had - the corpus has lost its seeds.\n"; \
		exit 1; \
	fi; \
	printf "check-seeds: %s committed seed(s), none named out of reach\n" "$$tracked"

check-reader: ## Fail if anything under src/ reads font bytes around the reader
# documentation/design.md section 6: every read of file data goes through
# GFNT_Reader. That is the mechanism behind the threat model rather than a
# style preference - a table cannot reach into its neighbour because the
# reader it holds spans only its own extent - and it is also what makes a
# fuzzer crash mean something, because a crash then implicates the reader or a
# read that went around it rather than every parser in the library.
#
# The checker runs each of its patterns against a planted violation in the
# same invocation, so a pattern that has rotted into matching nothing fails
# the build instead of reporting a clean tree.
	@python3 tools/check-reader.py

####################################################################
# Oracles
####################################################################
#
# documentation/design.md section 14.7. The
# references run in pinned containers, never on the host by default, and
# `make test` needs none of them: these targets are separate because a
# contributor without a container engine must still be able to run the suite
# and see that they did not run the differentials.
#
# GHOTI_ORACLE_REQUIRED=1 turns an unreachable reference from a loud SKIPPED
# into a failure, which is what a CI with the images wants.

ORACLE := tools/oracle
ORACLE_RUN := python3 $(ORACLE)/oracle_run.py

oracle-build: ## Build the oracle images from their pinned Containerfiles
	@printf "\n### Building the fontTools oracle image ###\n"
	podman build -t ghoti-font-oracle-fonttools:4.66.0 \
		-f $(ORACLE)/containers/fonttools/Containerfile \
		$(ORACLE)/containers/fonttools
	@printf "\n### Building the FreeType oracle image ###\n"
	podman build -t ghoti-font-oracle-freetype:2.14.3 \
		-f $(ORACLE)/containers/freetype/Containerfile \
		$(ORACLE)/containers/freetype
	@printf "\n### Building the HarfBuzz oracle image ###\n"
	podman build -t ghoti-font-oracle-harfbuzz:10.2.0 \
		-f $(ORACLE)/containers/harfbuzz/Containerfile \
		$(ORACLE)/containers/harfbuzz
	@printf "\n### Building the Pango oracle image ###\n"
	podman build -t ghoti-font-oracle-pango:1.56.3 \
		-f $(ORACLE)/containers/pango/Containerfile \
		$(ORACLE)/containers/pango

oracle-version: ## Print which references would answer, and fail if one would not
oracle-version:
	@GHOTI_ORACLE_REQUIRED=1 $(ORACLE_RUN) fonttools,freetype,harfbuzz -- true \
		&& printf "every reference is reachable and matches its pin\n"

oracle-corpus: ## Copy the image's fonts to build/oracle/corpus for both sides
	@python3 $(ORACLE)/corpus.py sfnt
	@python3 $(ORACLE)/corpus.py ebdt

oracle-corpus-clean: ## Remove the materialised corpus (it is cache, not content)
	@rm -rf build/oracle/corpus
	@printf "removed build/oracle/corpus\n"

check-oracle-ttx: ## Diff every parsed table's fields against fontTools
check-oracle-ttx: $(EXAMPLES)
	@$(ORACLE_RUN) fonttools -- python3 $(ORACLE)/ttx_diff.py --quiet

check-oracle: ## Run every oracle differential there is
check-oracle: check-oracle-ttx check-oracle-cmap check-oracle-glyf check-oracle-placement check-oracle-tt-decode check-oracle-hint check-oracle-hint-cff check-oracle-hint-probe check-oracle-hint-batteries check-oracle-hint-variable
check-oracle: check-oracle-cff check-oracle-bitmap check-oracle-eblc
check-oracle: check-oracle-var check-oracle-metrics check-oracle-hb
check-oracle: check-oracle-instances check-oracle-color check-oracle-colr-scene check-oracle-color-extents check-oracle-subset-color check-oracle-subset-math check-oracle-math check-oracle-rtlm check-oracle-subset-rename check-oracle-strike-images check-oracle-svg check-oracle-subset-strikes check-oracle-woff2 check-oracle-woff2-real check-oracle-woff2-write check-oracle-bitmap-write check-oracle-type1-write check-oracle-collection-write
check-oracle: check-oracle-gsub check-oracle-gpos check-oracle-would check-oracle-morx check-oracle-norm check-oracle-fallback check-oracle-uvs check-oracle-uvs

check-oracle-cmap: ## Diff every codepoint of every corpus font against fontTools
check-oracle-cmap: $(EXAMPLES)
	@$(ORACLE_RUN) fonttools -- python3 $(ORACLE)/cmap_diff.py --quiet

# The Adobe Font Metrics reader against fontTools' own. The files are the caller's (this
# repository carries no third-party metrics): AFM_FILES defaults to the URW++ set where the host has
# it, and an empty list fails rather than agreeing with itself. Not in check-oracle, whose image
# is not known to carry any AFM; run it where the files are, on the host's fontTools.
AFM_FILES ?= $(wildcard /usr/share/fonts/type1/urw-base35/*.afm)
check-oracle-afm: ## Diff the AFM reader's output on AFM_FILES against fontTools
check-oracle-afm: $(EXAMPLES)
	@python3 $(ORACLE)/afm_diff.py --quiet --binary $(APP_DIR)/examples/font-afm$(EXE_EXTENSION) $(AFM_FILES)

check-oracle-glyf: ## Diff every glyph's outline and path against fontTools, and its points and placement against FreeType
check-oracle-glyf: $(EXAMPLES)
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- \
		python3 $(ORACLE)/glyf_diff.py --quiet

check-oracle-placement: ## Where each glyph of the placement fixtures sits: this library against FreeType, with HarfBuzz and fontTools printed
check-oracle-placement: $(EXAMPLES)
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype,harfbuzz -- \
		python3 $(ORACLE)/placement_diff.py

# Both references, and for different reasons: fontTools holds this library to a
# 64th of a font unit on every point of every glyph, and FreeType is the only other
# implementation of the *normalisation* - which it must match to the bit, because
# this library does the same arithmetic on purpose - and of where a composite's
# components are placed. See tools/oracle/var_diff.py for what each is asked.
check-oracle-var: ## Diff every variable font's outlines at planned locations against fontTools and FreeType
check-oracle-var: $(EXAMPLES)
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- \
		python3 $(ORACLE)/var_diff.py --quiet

check-oracle-var-exhaustive: ## The same, over every glyph of every font
check-oracle-var-exhaustive: $(EXAMPLES)
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- \
		python3 $(ORACLE)/var_diff.py --stride 1 --quiet

# The same locations, asked how wide each glyph is and how tall a line, which `HVAR`
# and `MVAR` answer - or, with no `HVAR`, the phantom points `gvar` carries. See
# tools/oracle/metrics_var_diff.py for which cases the real fonts reach and which
# only the synthetic `variable-hvar.ttf` does.
check-oracle-metrics: ## Diff every variable font's advances and line metrics at planned locations against fontTools and FreeType
check-oracle-metrics: $(EXAMPLES)
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- \
		python3 $(ORACLE)/metrics_var_diff.py --quiet

# What a line of text shapes to, against HarfBuzz: every string of a corpus per
# script, over every sfnt in the image and every fixture, under the default
# features and under feature, language and range variations; and the fixtures'
# own cases, whose recorded answers (tests/data/golden/shape.txt) are checked
# against HarfBuzz here so that the unit suite's copy of them cannot go stale.
# See tools/oracle/hb_diff.py for what is explained by a named gap and what is not.
check-oracle-gsub: ## Shape random GSUB lookups here and in HarfBuzz and compare
check-oracle-gsub: $(EXAMPLES)
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/gsub_random_diff.py --seeds 1000
	@for s in khmr mym2 arab thai hang tibt bali sinh; do \
	  $(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/gsub_random_diff.py --script $$s --seeds 300 || exit 1; \
	done
	@for s in deva deva-old bng2 gur2 gjr2 ory2 tml2 tel2 knd2 mlm2 beng guru gujr orya taml telu knda mlym; do \
	  $(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/gsub_random_diff.py --script $$s --one-side --seeds 300 || exit 1; \
	done
	@for d in rtl ttb btt; do \
	  $(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/gsub_random_diff.py --direction $$d --seeds 200 || exit 1; \
	done
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/gsub_random_diff.py --script mixed --direction rtl --seeds 270
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/gsub_random_diff.py --languages --seeds 300
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/gsub_random_diff.py --languages --userfeatures --seeds 300
	@for s in latn arab khmr thai; do \
	  $(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/gsub_random_diff.py --gdef --script $$s --seeds 300 || exit 1; \
	done
	@for s in latn mixed; do \
	  $(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/gsub_random_diff.py --gdef --with-gpos --script $$s --seeds 300 || exit 1; \
	done
	@for d in ttb btt; do \
	  $(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/gsub_random_diff.py --with-vmtx --direction $$d --seeds 300 || exit 1; \
	done
	@for f in nukt akhn rphf rkrf pref blwf abvf half pstf vatu cjct init pres abvs blws psts haln; do \
	  $(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/indic_random_diff.py --scripts deva,beng,guru,gujr,orya,taml,telu,mlym \
	    --feat $$f --reveal --seeds 160 || exit 1; \
	done
	@for f in half cjct abvf akhn rkrf nukt pres rphf blwf pstf pref vatu; do \
	  $(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/indic_random_diff.py --scripts deva,beng,guru,gujr,orya,taml,telu,mlym \
	    --feat $$f --reveal --pairs --seeds 160 || exit 1; \
	done
	@for o in "" "--old 1"; do \
	  $(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/indic_random_diff.py $$o --seeds 1500 || exit 1; \
	done
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/gsub_random_diff.py --scriptsets --seeds 300
	@for s in hang khmr sinh arab; do \
	  $(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/gsub_random_diff.py --script $$s --direction ttb --seeds 200 || exit 1; \
	done
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/gsub_random_diff.py --script mixed --seeds 200
	@for s in latn khmr arab mixed; do \
	  $(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/gsub_random_diff.py --script $$s --seeds 300 --userfeatures || exit 1; \
	done

check-oracle-gpos: ## Shape random GPOS lookups here and in HarfBuzz and compare
check-oracle-gpos: $(EXAMPLES)
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/gpos_random_diff.py --seeds 1000
	@for d in rtl ttb btt; do \
	  $(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/gpos_random_diff.py --direction $$d --seeds 200 || exit 1; \
	done
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/gpos_random_diff.py --languages --seeds 300
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/gpos_random_diff.py --scriptsets --seeds 300
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/gpos_random_diff.py --userfeatures --seeds 200
	@for s in mixed arab hebr thai khmr mym2 tibt hang sinh bali beng taml; do \
	  $(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/gpos_random_diff.py --script $$s --seeds 200 || exit 1; \
	done

check-oracle-norm: ## Shape random cmaps over composing characters here and in HarfBuzz and compare
check-oracle-norm: $(EXAMPLES)
	@for s in latn hang arab thai hebr deva beng tibt khmr mymr; do \
	  $(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/norm_random_diff.py --script $$s --seeds 300 || exit 1; \
	done

check-oracle-fallback: ## Place marks over random glyph boxes, with no GPOS, here and in HarfBuzz
check-oracle-fallback: $(EXAMPLES)
	@for s in latn spaces hebr arab thai deva khmr mymr tibt bali; do \
	  $(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/fallback_random_diff.py --set $$s --seeds 200 || exit 1; \
	done
	@for s in latn deva khmr thai; do \
	  $(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/fallback_random_diff.py --set $$s --direction ttb --seeds 200 || exit 1; \
	done
	@for s in latn deva; do \
	  $(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/fallback_random_diff.py --set $$s --variable --seeds 200 || exit 1; \
	  $(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/fallback_random_diff.py --set $$s --variable --direction ttb --seeds 200 || exit 1; \
	done

check-oracle-uvs: ## Shape random variation-sequence cmaps and metrics tables here and in HarfBuzz and compare
check-oracle-uvs: $(EXAMPLES)
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/uvs_random_diff.py --seeds 300
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/metrics_random_diff.py --seeds 300
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/var_random_diff.py --seeds 300
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/var_random_diff.py --seeds 300 --avar
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/featvar_random_diff.py --seeds 300
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/featvar_random_diff.py --table gpos --seeds 300
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/featvar_random_diff.py --mvar --direction ttb --seeds 200
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/variable_vertical_diff.py
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/anchor_point_diff.py
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/varvert_random_diff.py --seeds 300

check-oracle-would: ## Compare whether random context lookups would substitute a pair, with HarfBuzz
check-oracle-would: $(EXAMPLES)
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/would_random_diff.py 300 5
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/would_random_diff.py 300 6
	@python3 $(ORACLE)/hb_would_golden.py $(APP_DIR)/would.txt && diff -q tests/data/golden/would.txt $(APP_DIR)/would.txt

check-oracle-morx: ## Shape random AAT morx, kerx and kern tables here and in HarfBuzz and compare
check-oracle-morx: $(EXAMPLES)
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/morx_random_diff.py --seeds 500 --dont 0
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/morx_random_diff.py --types 5 --dontins 0.3 --seeds 500
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/morx_random_diff.py --mort --types 5 --dontins 0.3 --seeds 300
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/morx_random_diff.py --seeds 500 --dont 0 --aatfeatures
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/morx_random_diff.py --seeds 1000 --dont 0.2 --coverage --delete 0.1 --aatfeatures
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/morx_random_diff.py --seeds 500 --types 2 --dont 0.3
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/morx_random_diff.py --seeds 500 --coverage --dont 0
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/morx_random_diff.py --mort --types 0,1,2,4 --dont 0.2 --coverage --seeds 500
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/morx_random_diff.py --mort --types 1,2 --dont 0.2 --seeds 1500
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/morx_random_diff.py --mort --types 0,1,4 --delete 0.3 --dont 0.2 --seeds 500
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/morx_random_diff.py --mort --types 0,1,2,4,5 --dont 0.2 --coverage --dontins 0.3 --delete 0.2 --seeds 1000
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/morx_random_diff.py --seeds 500 --delete 0.2 --dont 0.2 --coverage
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/morx_random_diff.py --seeds 300 --delete 0.2 --dont 0.2 --coverage --direction rtl
	@for m in "" --mort; do for d in "" ttb; do \
	  $(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/morx_random_diff.py $$m --with-gsub --with-gdef --types 0,1,2,4,5 $${d:+--direction $$d} --seeds 200 || exit 1; \
	done; done
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/kerx_random_diff.py --kinds 1 --dont 0.4 --seeds 300
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/kerx_random_diff.py --kinds 0,1,2,4,5,6 --cross 0.3 --seeds 300
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/kerx_random_diff.py --kinds 4,5 --dont 0.4 --seeds 200
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/kerx_random_diff.py --kinds 3 --seeds 300
	@for k in 0,2,6 1 4,5; do \
	  $(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/kerx_random_diff.py --with-gdef --kinds $$k --seeds 200 || exit 1; \
	done
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/kerx_random_diff.py --table kern --with-gdef --seeds 200
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/kerx_random_diff.py --table kern --apple --seeds 400
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/kerx_random_diff.py --table kern --apple --ms --seeds 400
	@for a in "" --ms; do for d in "" rtl ttb; do \
	  KA_CROSS=0.5 KA_VERT=0.4 $(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/kerx_random_diff.py --table kern --apple $$a --with-gdef --kinds 0,1,2,3 $${d:+--direction $$d} --seeds 300 || exit 1; \
	done; done
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/kerx_random_diff.py --table kern --apple --kinds 1 --subs 1 --dont 0.4 --seeds 400
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/kern_subset_random_diff.py --seeds 300
	@for t in latn native; do for o in "" "--gdef --glyf" "--vert --gdef --glyf"; do \
	  $(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/precedence_probe.py $$o --ltag $$t \
	    --scripts latn,arab,hebr,thai,deva,khmr,mymr,bali || exit 1; \
	done; done
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/mixed_random_diff.py --drop kerx --seeds 800
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/mixed_random_diff.py --drop morx,mort --kinds 0,2,4,5,6 --seeds 800
	@for d in "" rtl ttb; do \
	  $(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/kerx_random_diff.py --with-gpos $${d:+--direction $$d} --seeds 200 || exit 1; \
	done
	@for d in "" rtl ttb; do \
	  $(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/kerx_random_diff.py --trak $${d:+--direction $$d} --seeds 200 || exit 1; \
	done
	@for t in kerx kern; do for d in "" rtl ttb; do \
	  $(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/kerx_random_diff.py --table $$t $${d:+--direction $$d} --seeds 200 || exit 1; \
	done; done

check-oracle-hb: ## Diff what every corpus string shapes to against HarfBuzz
check-oracle-hb: $(EXAMPLES)
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/hb_diff.py --quiet \
		--check-golden tests/data/golden/shape.txt
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/hb_subset_golden.py
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/hb_random_golden.py $(APP_DIR)/shape-random.txt >/dev/null && diff -q tests/data/golden/shape-random.txt $(APP_DIR)/shape-random.txt

check-oracle-tt-decode: ## Decode every TrueType program of the corpus and compare with fontTools
check-oracle-tt-decode: $(EXAMPLES)
	@python3 $(ORACLE)/oracle_run.py fonttools -- \
		python3 $(ORACLE)/tt_decode_diff.py --quiet

check-oracle-hint: ## Hint glyphs of corpus fonts and compare every point with FreeType's
check-oracle-hint: $(EXAMPLES)
	@python3 $(ORACLE)/oracle_run.py freetype -- \
		python3 $(ORACLE)/hint_diff.py --version 35 --fonts 6 --ppem 11,12,17 --stride 9 --advance --quiet
	@python3 $(ORACLE)/oracle_run.py freetype -- \
		python3 $(ORACLE)/hint_diff.py --version 40 --fonts 6 --ppem 11,12,17 --stride 9 --advance --quiet

# CFF and Type 1 glyphs are hinted by their stems and blue zones (design.md section 8.5), by rules recovered from FreeType's
# answers rather than a specification, so this is the measure of them: the fraction of glyphs whose every point is
# FreeType's to the 1/64 pixel must stay over a floor set just under what the rules reach, and the floor is seen to bite.
check-oracle-hint-cff: ## Hint CFF and Type 1 glyphs and compare every point with FreeType's
check-oracle-hint-cff: $(EXAMPLES)
	@python3 $(ORACLE)/oracle_run.py freetype -- \
		python3 $(ORACLE)/hint_cff_diff.py --pool sfnt --ppem 9,12,17,32,48 --stride 13 --floor 0.89
	@python3 $(ORACLE)/oracle_run.py freetype -- \
		python3 $(ORACLE)/hint_cff_diff.py --pool type1 --ppem 9,12,17,32 --stride 17 --floor 0.92
	@python3 $(ORACLE)/oracle_run.py freetype -- \
		python3 $(ORACLE)/hint_cff_diff.py --pool sfnt --files tests/data/fonts/cff-seac-hints.otf,tests/data/fonts/cff-seac.otf \
		--ppem 9,12,15,17,32,48 --stride 1 --floor 1.0
	@python3 $(ORACLE)/oracle_run.py freetype -- \
		python3 $(ORACLE)/hint_cff_diff.py --pool type1 --files tests/data/fonts/type1-seac-hints.pfb,tests/data/fonts/type1.pfb \
		--ppem 9,12,15,17,32,48 --stride 1 --floor 1.0
	@python3 $(ORACLE)/oracle_run.py freetype -- \
		python3 $(ORACLE)/hint_cff_diff.py --pool sfnt --files tests/data/fonts/cff-stems.otf --ppem 9,12,17,24 --stride 1 --floor 0.83
	@python3 $(ORACLE)/oracle_run.py freetype -- python3 $(ORACLE)/hint_cff_golden.py $(APP_DIR)/hint-cff.txt >/dev/null
	@diff -q tests/data/golden/hint-cff.txt $(APP_DIR)/hint-cff.txt
	@if python3 $(ORACLE)/oracle_run.py freetype -- \
		python3 $(ORACLE)/hint_cff_diff.py --pool sfnt --fonts 2 --ppem 12 --stride 29 --floor 1.01 >/dev/null 2>&1; then \
		echo "check-oracle-hint-cff: a floor above 1 passed, so the floor does not bite"; exit 1; fi

check-oracle-autohint: ## The automatic hinter's model (blue zones, x-height scale, edges and stems, points) against FreeType's
check-oracle-autohint: $(EXAMPLES)
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- python3 $(ORACLE)/autohint_zones_diff.py
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- python3 $(ORACLE)/autohint_edges_diff.py --floor 0.859 --show 0
	@python3 $(ORACLE)/oracle_run.py freetype -- \
		python3 $(ORACLE)/hint_cff_diff.py --auto --pool sfnt --files tests/data/fonts/latin-boxes.ttf \
		--ppem 9,10,11,12,13,14,16,17,20,24,32 --stride 1 --floor 1.0 --advance-floor 1.0
	@python3 $(ORACLE)/oracle_run.py freetype -- \
		python3 $(ORACLE)/hint_cff_diff.py --auto --pool sfnt --files tests/data/fonts/latin-boxes-tall.ttf \
		--ppem 8,9,10,11,12,14,16,20,24 --stride 1 --floor 1.0 --advance-floor 1.0
	@python3 $(ORACLE)/oracle_run.py freetype -- \
		python3 $(ORACLE)/hint_cff_diff.py --auto --pool sfnt --files tests/data/fonts/latin-greek-boxes.ttf \
		--ppem 8,9,10,11,12,13,14,16,17,20,24,32 --stride 1 --floor 1.0 --advance-floor 1.0
	@python3 $(ORACLE)/oracle_run.py freetype -- \
		python3 $(ORACLE)/hint_cff_diff.py --auto --pool sfnt --files tests/data/fonts/latin-serifs.ttf \
		--ppem 9,10,11,12,13,14,16,17,20,24,32 --stride 1 --floor 1.0 --advance-floor 1.0
	@python3 $(ORACLE)/oracle_run.py freetype -- \
		python3 $(ORACLE)/hint_cff_diff.py --autoxy --pool sfnt --files tests/data/fonts/latin-serifs.ttf \
		--ppem 9,10,11,12,13,14,16,17,20,24,32 --stride 1 --floor 1.0 --advance-floor 1.0
	@python3 $(ORACLE)/oracle_run.py freetype -- \
		python3 $(ORACLE)/hint_cff_diff.py --autoxy --pool sfnt --files tests/data/fonts/latin-boxes.ttf \
		--ppem 9,10,11,12,13,14,16,17,20,24,32 --stride 1 --floor 1.0 --advance-floor 1.0
	@python3 $(ORACLE)/oracle_run.py freetype -- \
		python3 $(ORACLE)/hint_cff_diff.py --autoxy --pool sfnt --files tests/data/fonts/latin-greek-boxes.ttf \
		--ppem 8,9,10,11,12,13,14,16,17,20,24,32 --stride 1 --floor 1.0 --advance-floor 1.0
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- python3 $(ORACLE)/autohint_diff.py --floor 0.983 --show 0
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- python3 $(ORACLE)/autohint_diff.py --target normal --floor 0.949 --advance-floor 0.992 --show 0
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- python3 $(ORACLE)/autohint_diff.py --target normal --script greek --floor 0.925 --advance-floor 0.984 --show 0
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- python3 $(ORACLE)/autohint_diff.py --target normal --script cyrillic --floor 0.950 --advance-floor 0.991 --show 0
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- python3 $(ORACLE)/autohint_diff.py --script greek --floor 0.965 --show 0
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- python3 $(ORACLE)/autohint_diff.py --script cyrillic --floor 0.980 --show 0
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- python3 $(ORACLE)/autohint_diff.py --ppem 28,32,36,40,48 --floor 0.982 --show 0
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- python3 $(ORACLE)/autohint_diff.py --script greek --ppem 28,32,36,40,48 --floor 0.965 --show 0
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- python3 $(ORACLE)/autohint_diff.py --script cyrillic --ppem 28,32,36,40,48 --floor 0.981 --show 0
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- python3 $(ORACLE)/autohint_diff.py --target normal --ppem 28,32,36,40,48 --floor 0.936 --advance-floor 0.974 --show 0
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- python3 $(ORACLE)/autohint_diff.py --target normal --script greek --ppem 28,32,36,40,48 --floor 0.910 --advance-floor 0.974 --show 0
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- python3 $(ORACLE)/autohint_diff.py --target normal --script cyrillic --ppem 28,32,36,40,48 --floor 0.936 --advance-floor 0.974 --show 0
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- python3 $(ORACLE)/autohint_diff.py --script latin --floor 0.982 --show 0 \
		NotoSans-Regular.ttf NotoSans-Bold.ttf
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- python3 $(ORACLE)/autohint_diff.py --script 02B9-02DF --floor 0.977 --show 0 \
		DejaVuSans.ttf DejaVuSans-Bold.ttf DejaVuSerif.ttf LiberationSans-Regular.ttf LiberationSerif-Regular.ttf
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- python3 $(ORACLE)/autohint_diff.py --script 0300-036F --floor 0.934 --show 0 \
		DejaVuSans.ttf DejaVuSans-Bold.ttf DejaVuSerif.ttf LiberationSans-Regular.ttf LiberationSerif-Regular.ttf
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- python3 $(ORACLE)/autohint_diff.py --script 0384-0385 --floor 0.966 --show 0 \
		DejaVuSans.ttf DejaVuSans-Bold.ttf DejaVuSerif.ttf LiberationSans-Regular.ttf LiberationSerif-Regular.ttf
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- python3 $(ORACLE)/autohint_script_gates.py
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- python3 $(ORACLE)/autohint_diff.py --script hebrew --floor 0.992 --show 0 \
		DejaVuSans.ttf DejaVuSans-Bold.ttf LiberationSans-Regular.ttf
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- python3 $(ORACLE)/autohint_diff.py --script arabic --floor 0.636 --show 0 \
		DejaVuSans.ttf DejaVuSans-Bold.ttf
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- python3 $(ORACLE)/autohint_diff.py --script georgian --floor 0.883 --show 0 \
		DejaVuSans.ttf DejaVuSans-Bold.ttf
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- python3 $(ORACLE)/autohint_diff.py --script armenian --floor 0.989 --show 0 \
		NotoSansArmenian-Regular.ttf NotoSansArmenian-Bold.ttf DejaVuSans.ttf DejaVuSans-Bold.ttf

check-oracle-hint-probe: ## Run random hinting programs through this library and FreeType and compare every point
check-oracle-hint-probe: $(EXAMPLES)
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- \
		python3 $(ORACLE)/hint_probe_diff.py --seed 51 --fonts 4 --glyphs 100 --steps 1 --vectors axis --version 35 --show 0
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- \
		python3 $(ORACLE)/hint_probe_diff.py --seed 52 --fonts 4 --glyphs 100 --steps 8 --vectors axis --version 35 --show 0
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- \
		python3 $(ORACLE)/hint_probe_diff.py --seed 53 --fonts 4 --glyphs 60 --composites 30 --steps 4 --vectors axis --version 40 --show 0
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- \
		python3 $(ORACLE)/hint_probe_diff.py --seed 73 --fonts 4 --glyphs 100 --steps 6 --vectors axis --version 40 --wild 0.3 --ppem 12,17 --show 0
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- \
		python3 $(ORACLE)/hint_probe_diff.py --seed 74 --fonts 4 --glyphs 100 --steps 6 --vectors axis --version 35 --wild 0.3 --ppem 12,17 --show 0

check-oracle-hint-variable: ## Hint variable fonts at several locations and compare with FreeType's, within one 26.6 unit
check-oracle-hint-variable: $(EXAMPLES)
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- \
		python3 $(ORACLE)/hint_diff.py --version 40 --corpus variable --ppem 12,16 --stride 9 --coords 16384 --advance --tolerance 1 --quiet
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- \
		python3 $(ORACLE)/hint_diff.py --version 35 --corpus variable --ppem 13 --stride 9 --coords -8192 --advance --tolerance 1 --quiet
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- \
		python3 $(ORACLE)/hint_probe_diff.py --seed 54 --fonts 4 --glyphs 60 --composites 20 --steps 1 --vectors axis --version 40 --variable hvar --coords "-;16384;-16384;8192" --ppem 16 --show 0 --tolerance 1
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- \
		python3 $(ORACLE)/hint_probe_diff.py --seed 55 --fonts 4 --glyphs 100 --steps 1 --vectors axis --version 35 --variable 1 --coords "8192;-3000" --ppem 11,16 --show 0 --tolerance 1

check-oracle-hint-batteries: ## Sweep each instruction's thresholds and ties against FreeType
check-oracle-hint-batteries: $(EXAMPLES)
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- python3 $(ORACLE)/hint_batteries.py
# And the answers the unit tests replay are still the ones the reference gives.
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- python3 $(ORACLE)/hint_golden.py $(APP_DIR)/hint-golden >/dev/null
	@diff -q tests/data/golden/hint-batteries.txt $(APP_DIR)/hint-golden/hint-batteries.txt

check-hint-point-mutations: ## Plant point-instruction defects; the FreeType comparison must refuse each
check-hint-point-mutations: $(EXAMPLES)
	@PREFIX="$(PREFIX)" BUILD="$(BUILD)" python3 $(ORACLE)/hint_mutation_check.py

check-hint-mutations: ## Plant decoder defects; the unit tests and the fontTools comparison must both refuse each
check-hint-mutations: $(APP_DIR)/testHint$(EXE_EXTENSION) $(EXAMPLES)
	@PREFIX="$(PREFIX)" BUILD="$(BUILD)" python3 $(ORACLE)/tt_decode_mutation_check.py

check-hint-cff-mutations: ## Plant defects in the CFF and Type 1 hinter; FreeType's comparison or the unit tests must refuse each
check-hint-cff-mutations: $(APP_DIR)/testCff$(EXE_EXTENSION) $(EXAMPLES)
	@PREFIX="$(PREFIX)" BUILD="$(BUILD)" python3 $(ORACLE)/hint_cff_mutation_check.py

check-autohint-mutations: ## Plant defects in the automatic hinter; FreeType's comparison or the unit tests must refuse each
check-autohint-mutations: $(APP_DIR)/testAutofit$(EXE_EXTENSION) $(EXAMPLES)
	@PREFIX="$(PREFIX)" BUILD="$(BUILD)" python3 $(ORACLE)/autohint_mutation_check.py

check-hint: ## Every TrueType hinting gate: the unit tests, the fontTools comparison and its mutation check
check-hint: $(APP_DIR)/testHint$(EXE_EXTENSION) $(APP_DIR)/testHint_vm$(EXE_EXTENSION) $(APP_DIR)/testHint_point$(EXE_EXTENSION) $(APP_DIR)/testHint_glyph$(EXE_EXTENSION) $(APP_DIR)/testHint_api$(EXE_EXTENSION) $(APP_DIR)/testHint_variation$(EXE_EXTENSION) $(APP_DIR)/testHint_tolerance$(EXE_EXTENSION) $(APP_DIR)/testHint_oom$(EXE_EXTENSION)
check-hint: check-oracle-tt-decode check-hint-mutations check-oracle-hint check-oracle-hint-probe check-oracle-hint-batteries check-oracle-hint-variable check-hint-point-mutations
	@for t in testHint testHint_vm testHint_point testHint_glyph testHint_api testHint_variation testHint_tolerance testHint_oom; do \
		LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/$$t$(EXE_EXTENSION) --gtest_brief=1 || exit 1; \
	done

check-oracle-math: ## Read every MATH table through the public reader and hold it to fontTools
check-oracle-math: $(EXAMPLES)
	@$(ORACLE_RUN) fonttools -- sh -c '$(ORACLE)/fetch-stix.sh && python3 $(ORACLE)/math_read_diff.py'

check-oracle-rtlm: ## Ask for glyphs' `rtlm` forms in real fonts (fontTools) and in random ones (HarfBuzz)
check-oracle-rtlm: $(EXAMPLES)
	@$(ORACLE_RUN) fonttools -- python3 $(ORACLE)/rtlm_diff.py
	@$(ORACLE_RUN) harfbuzz -- python3 $(ORACLE)/rtlm_random_diff.py --seeds 1000

check-oracle-instances: ## List the named instances of the variable corpus fonts as fontconfig does
check-oracle-instances: $(EXAMPLES)
	@$(ORACLE_RUN) pango -- python3 $(ORACLE)/instance_diff.py

check-oracle-color: ## Read every CPAL palette and COLR layer of the color fixtures and diff against fontTools
check-oracle-color: $(EXAMPLES)
	@$(ORACLE_RUN) fonttools -- python3 $(ORACLE)/color_diff.py --quiet

check-oracle-colr-scene: ## Lower every COLR glyph of the color fonts into a scene and diff against a lowering from fontTools
check-oracle-colr-scene: $(EXAMPLES)
	@$(ORACLE_RUN) fonttools -- python3 $(ORACLE)/colr_scene_diff.py --quiet

.PHONY: check-colr-lowered-hash
check-colr-lowered-hash: ## Every color glyph of the real color fonts lowers except the committed refusals, and each font's lowered lists hash to the committed value
check-colr-lowered-hash: $(EXAMPLES)
	@python3 tools/check_colr_lowered.py

check-oracle-color-extents: ## Measure every glyph of every color font and diff against HarfBuzz
check-oracle-color-extents: $(EXAMPLES)
	@$(ORACLE_RUN) fonttools,harfbuzz -- python3 $(ORACLE)/color_extents_diff.py --quiet

check-oracle-strike-images: ## Read every picture of every color bitmap strike and diff against fontTools and Pillow
check-oracle-strike-images: $(EXAMPLES)
	@$(ORACLE_RUN) fonttools -- python3 $(ORACLE)/strike_image_diff.py --quiet

check-oracle-svg: ## Read every `SVG ` document of every font that has the table and diff against fontTools
check-oracle-svg: $(EXAMPLES)
	@$(ORACLE_RUN) fonttools -- python3 $(ORACLE)/svg_diff.py --quiet

check-oracle-subset-strikes: ## Subset every font with bitmap strikes and read the pictures back through fontTools and HarfBuzz
check-oracle-subset-strikes: $(EXAMPLES)
	@$(ORACLE_RUN) fonttools,harfbuzz -- python3 $(ORACLE)/subset_strike_diff.py --quiet

check-oracle-woff2: ## Wrap every corpus font as WOFF 2 with fontTools, unwrap it here, and compare
check-oracle-woff2: $(EXAMPLES)
	@$(ORACLE_RUN) fonttools -- python3 $(ORACLE)/woff2_diff.py --quiet

check-oracle-woff2-real: ## Read real WOFF 2 files (the W3C suite, IBM Plex, Source Code Pro) here and in fontTools
check-oracle-woff2-real: $(EXAMPLES)
	@$(ORACLE_RUN) fonttools -- python3 $(ORACLE)/woff2_real_diff.py --quiet

check-oracle-woff2-write: ## Write every corpus font as WOFF 2 here and read it back here and in fontTools
check-oracle-woff2-write: $(EXAMPLES)
	@$(ORACLE_RUN) fonttools -- python3 $(ORACLE)/woff2_write_diff.py --quiet

check-oracle-bitmap-write: ## Write every real bitmap font as PCF and BDF; read back here and in Pillow
check-oracle-bitmap-write: $(EXAMPLES)
	@$(ORACLE_RUN) fonttools -- python3 $(ORACLE)/bitmap_write_diff.py --quiet

check-oracle-type1-write: ## Write every Type 1 program as PFA and PFB and read it back in fontTools
check-oracle-type1-write: $(EXAMPLES)
	@$(ORACLE_RUN) fonttools -- python3 $(ORACLE)/type1_write_diff.py --quiet

check-oracle-collection-write: ## Write every real collection as a TTC and a WOFF 2 collection and read both back
check-oracle-collection-write: $(EXAMPLES)
	@$(ORACLE_RUN) fonttools -- python3 $(ORACLE)/collection_write_diff.py --quiet

check-oracle-subset-color: ## Subset every static color font and read the COLR and CPAL back through fontTools
check-oracle-subset-color: $(EXAMPLES)
	@$(ORACLE_RUN) fonttools -- python3 $(ORACLE)/subset_color_diff.py --quiet

check-oracle-subset-math: ## Subset every corpus font with a MATH table and hold the table to fontTools
check-oracle-subset-math: $(EXAMPLES)
	@$(ORACLE_RUN) fonttools -- python3 $(ORACLE)/math_subset_diff.py --quiet

check-oracle-subset-rename: ## Subset every corpus font under a new family name and read the `name` tables back through fontTools
check-oracle-subset-rename: $(EXAMPLES)
	@$(ORACLE_RUN) fonttools -- python3 $(ORACLE)/subset_rename_diff.py --quiet

check-oracle-subset: ## Subset every corpus font, ids retained and renumbered; hold HarfBuzz's shaping and fontTools' closure to it
check-oracle-subset: $(EXAMPLES)
	@$(ORACLE_RUN) harfbuzz,fonttools -- python3 $(ORACLE)/subset_diff.py --quiet
	@$(ORACLE_RUN) harfbuzz,fonttools -- python3 $(ORACLE)/subset_diff.py --renumber --quiet

check-oracle-cff: ## Diff every CFF glyph's program, path and advance against fontTools
check-oracle-cff: $(EXAMPLES)
	@python3 $(ORACLE)/oracle_run.py fonttools -- \
		python3 $(ORACLE)/cff_diff.py --quiet

check-oracle-codes: ## Diff code to glyph and CID to glyph against fontTools
check-oracle-codes: $(EXAMPLES)
	@python3 $(ORACLE)/oracle_run.py fonttools -- \
		python3 $(ORACLE)/code_diff.py

check-oracle-instance: ## Diff written static instances against fontTools' instancer
check-oracle-instance: $(EXAMPLES)
	@python3 $(ORACLE)/instance_diff.py

check-oracle-bitmap: ## Diff every PCF and BDF glyph's pixels against Pillow
check-oracle-bitmap: $(EXAMPLES)
	@python3 $(ORACLE)/oracle_run.py fonttools -- \
		python3 $(ORACLE)/bitmap_diff.py --quiet

# **No -exhaustive variant**, and the absence is the point: this corpus is two
# fonts, so the exhaustive run *is* the gate. Every other differential here
# samples because its corpus is 329 fonts and an exhaustive pass is minutes; this
# one compares all 1.8 million facts of each face in eleven seconds of reference
# time, and a strided default would leave the format's only real population
# sampled for no saving worth having. `--stride` exists for a developer looking
# at one font.
check-oracle-eblc: ## Diff every EBLC/EBDT strike against fontTools and FreeType both
check-oracle-eblc: $(EXAMPLES)
	@python3 $(ORACLE)/oracle_run.py fonttools,freetype -- \
		python3 $(ORACLE)/eblc_diff.py --quiet

check-oracle-bitmap-exhaustive: ## The same, over every glyph of every font
check-oracle-bitmap-exhaustive: $(EXAMPLES)
	@python3 $(ORACLE)/oracle_run.py fonttools -- \
		python3 $(ORACLE)/bitmap_diff.py --stride 1 --quiet

check-oracle-cff-exhaustive: ## The same, over every glyph of every font
check-oracle-cff-exhaustive: $(EXAMPLES)
	@python3 $(ORACLE)/oracle_run.py fonttools -- \
		python3 $(ORACLE)/cff_diff.py --stride 1 --quiet

check-oracle-glyf-exhaustive: ## The same, over every glyph of every font
check-oracle-glyf-exhaustive: $(EXAMPLES)
	@python3 $(ORACLE)/oracle_run.py fonttools -- \
		python3 $(ORACLE)/glyf_diff.py --stride 1 --quiet

check-oracle-cmap-exhaustive: ## The same, over all 1,114,112 codepoints
check-oracle-cmap-exhaustive: $(EXAMPLES)
	@$(ORACLE_RUN) fonttools -- python3 $(ORACLE)/cmap_diff.py --quiet \
		--exhaustive $(ORACLE_FONTS)

####################################################################
# Fixtures
####################################################################
#
# documentation/design.md section 14.5: the unit fixtures are ours, built by
# tools/fixtures/make_fixtures.py from outlines in that file, and committed
# under tests/data/fonts/. No third-party font is committed to this repository;
# the real fonts a differential needs live only in the oracle image.
#
# The generator runs in the *same* pinned image as the differentials, which is
# what makes byte identity a meaningful claim (section 14.7): a fixture's bytes
# are whatever fontTools 4.66.0 wrote, so a host upgrade cannot move them and
# the fixture and the oracle agree on what a table is.
#
# `check-fixtures` is not in TEST_GATES, for the same reason no oracle target
# is. What `make test` does cover is stronger than it looks: testFixtures loads
# every committed fixture and asserts what it contains, so a corrupted or
# missing fixture fails the suite on a machine with no container engine. What
# needs the image is only the claim that the bytes can be *regenerated*.

FIXTURES := tools/fixtures

fixtures: ## Regenerate the committed fixtures and install them (deliberate)
	@python3 $(FIXTURES)/check_fixtures.py --update

fixtures-list: ## Print the fixture set and what each one exercises
# In the image, because the generator imports fontTools to be able to name its
# own set. tests/data/fonts/MANIFEST says the same thing with no container.
	@$(ORACLE_RUN) fonttools -- python3 $(FIXTURES)/make_fixtures.py --list

check-fixtures: ## The committed fixtures are byte-identical to a fresh generation
	@python3 $(FIXTURES)/check_fixtures.py --quiet

####################################################################
# Generated vectors
####################################################################
#
# documentation/design.md section 14: a vector comes from an oracle and is never
# written from memory. Two of them are generated from the pinned image and
# committed - the 258-entry standard Macintosh glyph order that `post` format
# 1.0 is and format 2.0 indexes into, and the single-byte Macintosh `name`
# encodings.
#
# Three gates cover them and the split is deliberate, as `unicode`'s UCD tables
# are split:
#
#   check-vectors   a table edited by hand, or a generator changed without
#                   regenerating          needs the image
#   testVectors     the compiled-in tables against the committed text in
#                   tests/data/vectors/   needs nothing, runs in `make test`
#   check-oracle-ttx   the tables' *use*: every post glyph name and Macintosh
#                   name record of 344 faces    needs the image
#
# Only the last can find a table wrong about reality; only the first two can
# find one edited. A gate that skips when its data is absent is the mistake
# section 2's M4 names, so neither container gate skips - and the one that needs
# no container is why that costs nothing.

VECTORS := tools/vectors

####################################################################
# The golden-bitmap gate (documentation/design.md section 14.4)
####################################################################

# Two targets over one committed artifact, answering two questions. `testGolden`
# in the unit suite re-renders on this machine and catches an unintended change
# to the rasteriser; `check-golden` builds the library for three big-endian
# targets and requires the same renderings, which is the only thing here that can
# see a host-dependent read or a `float` in the path from a font's bytes to a
# pixel. Neither is in TEST_GATES: the first is a test, and the second needs a
# container with the cross compilers.
GOLDEN := tools/golden

golden: ## Rewrite the committed renderings (deliberate)
golden: $(EXAMPLES)
	@python3 $(GOLDEN)/make_golden.py

check-golden: ## The committed renderings, reproduced on three big-endian targets
check-golden: $(APP_DIR)/$(TARGET) $(EXAMPLES)
	@python3 $(GOLDEN)/check_golden.py

check-raster-mutations: ## Plant defects in the rasteriser's glue (the frame, the view); the unit and golden tests must refuse each
check-raster-mutations: $(APP_DIR)/testRaster$(EXE_EXTENSION) $(APP_DIR)/testGolden$(EXE_EXTENSION)
	@PREFIX="$(PREFIX)" BUILD="$(BUILD)" python3 tools/raster_mutation_check.py

# The glyph path provider (story 14b; design.md section 8.7). The first gate is in
# TEST_GATES: every header this library installs is preprocessed and must name no
# floating type (AD-5, CAP-10), and nor may the code from an outline to coverage
# or to a device path; it plants a `double` and requires it refused. The second
# plants defects in the provider, the one rounding and the renderer's use of it,
# and the scene, unhinted, golden and raster tests must refuse each.
check-float-free: $(LIBVER_GEN) ## Fail if a GFNT_ header, or the outline-to-pixels code, names a floating type
	@python3 tools/check-float-free.py --cc '$(CC)' --flags '$(INCLUDE)' include/ghoti.io/font/*.h \
		--sources src/scene/*.c src/raster/*.c src/outline/*.c

check-colr-mutations: ## Plant defects in the COLR lowering; the tests or the fontTools differential must refuse each
check-colr-mutations: $(APP_DIR)/testScene_color$(EXE_EXTENSION) $(EXAMPLES)
	@PREFIX="$(PREFIX)" BUILD="$(BUILD)" python3 tools/colr_mutation_check.py

check-placement-mutations: ## Plant defects in where a glyf glyph's origin is; the unit tests must refuse each
check-placement-mutations: $(APP_DIR)/testPlacement$(EXE_EXTENSION) $(APP_DIR)/testGlyf$(EXE_EXTENSION) $(APP_DIR)/testVariation$(EXE_EXTENSION)
check-placement-mutations: $(APP_DIR)/testHint_glyph$(EXE_EXTENSION) $(APP_DIR)/testHint_variation$(EXE_EXTENSION)
	@PREFIX="$(PREFIX)" BUILD="$(BUILD)" python3 tools/placement_mutation_check.py

check-scene-mutations: ## Plant defects in the provider and the one rounding; the tests must refuse each
check-scene-mutations: $(APP_DIR)/testScene$(EXE_EXTENSION) $(APP_DIR)/testUnhinted$(EXE_EXTENSION)
	@PREFIX="$(PREFIX)" BUILD="$(BUILD)" python3 tools/scene_mutation_check.py

# The cross-target probe (tools/scene-hash.c): AD-5's and AD-1's fixtures drawn
# through shape-cpu, both equalities checked, and a hash of the pixels, which
# tests/data/golden/scene.hash commits and suite/tools/xarch/shape.sh and
# xwin/shape.sh require on every target. check-scene-hash, in TEST_GATES,
# requires it here and sees its plant refused; scene-hash rewrites it.
SCENE_HASH := $(APP_DIR)/tools/scene-hash$(EXE_EXTENSION)
$(SCENE_HASH): tools/scene-hash.c $(APP_DIR)/$(STATIC_TARGET) \
		$(FLAGS_STAMP) | $(APP_DIR)/$(TARGET)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(INCLUDE) -o $@ $< $(LDFLAGS) $(FONTLIBRARY) $(DEP_LIBS) -lm

check-scene-hash: $(SCENE_HASH) ## The provider's cross-target probe prints the committed hash here
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" python3 tools/check-scene-hash.py $(SCENE_HASH) tests/data/fonts

scene-hash: $(SCENE_HASH) ## Rewrite tests/data/golden/scene.hash (deliberate)
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" python3 tools/check-scene-hash.py $(SCENE_HASH) tests/data/fonts --update

# The scene example (examples/font-scene.c; story 16 of the shape family's first milestone): text from a font in a
# retained scene, rendered by shape-cpu and the test sink, a driver's edit and a damage-limited frame. An example that
# is only compiled rots, so this runs it on a committed fixture and compares what it prints with
# tests/data/golden/scene-example.txt; the comparison is first seen to fail, on other text. The same program on a
# real hinted font is the suite's success scene (suite/tools/shape-success, xarch/shape.sh section 10).
SCENE_EXAMPLE := $(APP_DIR)/examples/font-scene$(EXE_EXTENSION)

check-scene-example: $(SCENE_EXAMPLE) ## Run the scene example on a fixture; its output must be the golden
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(SCENE_EXAMPLE) tests/data/fonts/basic.ttf BA > $(BUILD_DIR)/scene-example-control.out || \
		{ printf 'check-scene-example: FAIL: the example exited non-zero on the control\n' >&2; exit 1; }
	@if cmp -s $(BUILD_DIR)/scene-example-control.out tests/data/golden/scene-example.txt; then \
		printf 'check-scene-example: FAIL: other text printed the golden; the comparison sees nothing\n' >&2; exit 1; fi
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(SCENE_EXAMPLE) tests/data/fonts/basic.ttf AB > $(BUILD_DIR)/scene-example.out || \
		{ printf 'check-scene-example: FAIL: the example exited non-zero\n' >&2; cat $(BUILD_DIR)/scene-example.out >&2; exit 1; }
	@diff -u tests/data/golden/scene-example.txt $(BUILD_DIR)/scene-example.out || \
		{ printf 'check-scene-example: FAIL: the output moved (make scene-example rewrites the golden, deliberately)\n' >&2; exit 1; }
	@printf 'check-scene-example: the example printed the golden, and other text did not\n'

scene-example: $(SCENE_EXAMPLE) ## Rewrite tests/data/golden/scene-example.txt (deliberate)
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(SCENE_EXAMPLE) tests/data/fonts/basic.ttf AB > tests/data/golden/scene-example.txt

# Every harness's committed seeds, replayed in an ordinary build with the build's own compiler (story 16 of the
# shape family's first milestone; CAP-15): a seed a campaign kept is a test, not a campaign to repeat, and needs no
# clang. tests/fuzz/replay_main.cpp feeds each file once. A harness whose corpus directory holds no committed seed
# fails the gate unless it is named in FUZZ_REPLAY_UNSEEDED, so a lost corpus cannot pass as an empty one. The gate
# is seen to fail first: the replay built with GFNT_REPLAY_PLANT aborts after its first input.
FUZZ_REPLAY_DIR := $(APP_DIR)/fuzz-replay
FUZZ_REPLAY_HARNESSES := $(sort $(patsubst tests/fuzz/%.cpp,%,$(wildcard tests/fuzz/fuzz_*.cpp)))
FUZZ_REPLAY_UNSEEDED :=

$(FUZZ_REPLAY_DIR)/%$(EXE_EXTENSION): tests/fuzz/%.cpp tests/fuzz/replay_main.cpp $(APP_DIR)/$(STATIC_TARGET) \
		$(FLAGS_STAMP) | $(APP_DIR)/$(TARGET)
	@mkdir -p $(@D)
	@$(CXX) -std=c++20 -O1 -g -w -DGFNT_STATIC $(INCLUDE) -o $@ $< tests/fuzz/replay_main.cpp $(LDFLAGS) $(FONTLIBRARY) $(DEP_LIBS) -lm

$(FUZZ_REPLAY_DIR)/planted$(EXE_EXTENSION): tests/fuzz/fuzz_raster.cpp tests/fuzz/replay_main.cpp \
		$(APP_DIR)/$(STATIC_TARGET) $(FLAGS_STAMP) | $(APP_DIR)/$(TARGET)
	@mkdir -p $(@D)
	@$(CXX) -std=c++20 -O1 -g -w -DGFNT_STATIC -DGFNT_REPLAY_PLANT $(INCLUDE) -o $@ $< tests/fuzz/replay_main.cpp $(LDFLAGS) $(FONTLIBRARY) $(DEP_LIBS) -lm

fuzz-replay: $(addprefix $(FUZZ_REPLAY_DIR)/,$(addsuffix $(EXE_EXTENSION),$(FUZZ_REPLAY_HARNESSES) planted)) ## Replay every harness's committed seeds
	@seeds=$$(ls tests/fuzz/corpus/raster/*.seed); \
	if LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(FUZZ_REPLAY_DIR)/planted$(EXE_EXTENSION) $$seeds > $(BUILD_DIR)/fuzz-replay.log 2>&1; then \
		printf 'fuzz-replay: FAIL: the planted replay exited 0; this gate cannot see a crash\n' >&2; exit 1; fi
	@status=0; total=0; for h in $(FUZZ_REPLAY_HARNESSES); do \
		name=$${h#fuzz_}; seeds=$$(ls tests/fuzz/corpus/$$name/*.seed 2>/dev/null); \
		if [ -z "$$seeds" ]; then \
			case " $(FUZZ_REPLAY_UNSEEDED) " in *" $$name "*) printf 'fuzz-replay: %s has no committed seeds (FUZZ_REPLAY_UNSEEDED)\n' "$$name"; continue;; esac; \
			printf 'fuzz-replay: FAIL: %s has no committed seeds\n' "$$name" >&2; status=1; continue; fi; \
		n=$$(echo "$$seeds" | wc -l); total=$$((total + n)); \
		if ! LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(FUZZ_REPLAY_DIR)/$$h$(EXE_EXTENSION) $$seeds > $(BUILD_DIR)/fuzz-replay.log 2>&1; then \
			printf 'fuzz-replay: FAIL: %s crashed on %s\n' "$$name" "$$(grep '^replay: ' $(BUILD_DIR)/fuzz-replay.log | tail -1 | cut -c9-)" >&2; \
			tail -20 $(BUILD_DIR)/fuzz-replay.log >&2; status=1; fi; \
	done; \
	[ $$status -eq 0 ] && printf 'fuzz-replay: %d committed seeds replayed without a crash; the planted replay was seen to fail\n' $$total; \
	exit $$status

gen-vectors: ## Regenerate the committed vectors from the pinned image
	@python3 $(VECTORS)/check_vectors.py --update

check-vectors: ## Fail if a committed vector is not what the generator emits
	@python3 $(VECTORS)/check_vectors.py --quiet

####################################################################
# Tier layering
####################################################################
#
# documentation/design.md section 4: five tiers and a writer, split by what a
# consumer pays for and what each touches. Tier 0 parses; 1 rasterises; 2
# shapes; 3 lays out; 4 touches the operating system; W writes, on tier 0
# alone. Nothing in tier n includes a tier n+1 header. The gate is here rather
# than remembered because the symptom of breaking it is not a compile error -
# it is image discovering, at link time, that drawing a label now scans the
# font directories.
#
# Headers and directories that do not exist yet are listed so that they are
# placed the moment they do; grep ignores a missing path.

# src/glyph/ is not in design.md section 15's sketch of this tree: the glyph
# kinds and the strike policy are face-level questions rather than a table
# parser, so they get the module their header is named after.
TIER0_FILES := include/ghoti.io/font/core.h include/ghoti.io/font/blob.h \
	include/ghoti.io/font/face.h include/ghoti.io/font/metrics.h \
	include/ghoti.io/font/cmap.h include/ghoti.io/font/name.h \
	include/ghoti.io/font/glyph.h include/ghoti.io/font/bitmap.h \
	include/ghoti.io/font/color.h include/ghoti.io/font/variation.h include/ghoti.io/font/stat.h include/ghoti.io/font/feat.h include/ghoti.io/font/featurevar.h \
	include/ghoti.io/font/cvt.h include/ghoti.io/font/hint.h \
	include/ghoti.io/font/font.h include/ghoti.io/font/allocator.h \
	src/core/*.c src/core/*.h src/reader/*.c src/reader/*.h src/blob/*.c src/blob/*.h \
	src/sfnt/*.c src/sfnt/*.h src/woff/*.c src/woff/*.h src/tables/*.c src/tables/*.h \
	src/cmap/*.c src/cmap/*.h src/name/*.c src/name/*.h \
	src/bitmap/*.c src/bitmap/*.h src/color/*.c src/color/*.h src/var/*.c src/var/*.h \
	src/glyph/*.c src/glyph/*.h src/data/*.c src/data/*.h src/font.c
TIER0_FORBIDDEN := font/(outline|raster|shape|discover|write)\.h

# The outline *producers* are tier 1, not tier 0, and this list said otherwise
# until the first of them existed. design.md section 4.1 gives `glyf` and the
# charstring interpreters to `outline.h`, so each of them includes a tier 1
# header by construction - they exist to return a GFNT_Outline. Filing them
# with the other table parsers grouped them by what they read rather than by
# what they produce, and the gate would have fired on the first one to land,
# for the right reason under a misleading message.
TIER1_FILES := include/ghoti.io/font/outline.h include/ghoti.io/font/raster.h \
	include/ghoti.io/font/charstring.h include/ghoti.io/font/hint.h \
	src/hint/*.c src/hint/*.h src/outline/*.c src/outline/*.h src/raster/*.c src/raster/*.h \
	src/glyf/*.c src/glyf/*.h src/cff/*.c src/cff/*.h \
	src/type1/*.c src/type1/*.h src/charstring/*.c src/charstring/*.h \
	include/ghoti.io/font/scene.h src/scene/*.c src/scene/*.h
TIER1_FORBIDDEN := font/(shape|discover|write)\.h

TIER2_FILES := include/ghoti.io/font/shape.h \
	src/layout_tables/*.c src/layout_tables/*.h src/shape/*.c src/shape/*.h \
	src/shapers/*.c src/shapers/*.h
TIER2_FORBIDDEN := font/(discover|write)\.h

TIER4_FILES := include/ghoti.io/font/discover.h include/ghoti.io/font/match.h src/discover/*.c src/discover/*.h
TIER4_FORBIDDEN := font/(outline|raster|shape|write)\.h

TIER5_FILES := include/ghoti.io/font/provider.h src/provider/*.c src/provider/*.h
TIER5_FORBIDDEN := font/write\.h

TIERW_FILES := include/ghoti.io/font/write.h src/write/*.c src/write/*.h
TIERW_FORBIDDEN := font/(outline|raster|shape|discover)\.h

# The instance writer draws: a CFF2's charstrings are written from its outlines at
# the location, so it needs tier 1 (design.md section 12.5).
LAYERING_EXEMPT := src/write/instance.c

# One rule, applied to each tier in turn. Spelled as a macro rather than a
# loop over a packed string: the forbidden pattern is an alternation and so
# contains "|" itself, which a loop that splits on "|" silently cuts in half -
# leaving a check that passes on everything, including a violation. The
# design is chron's.
#
# $1 = tier number, $2 = forbidden header pattern, $3 = the tier's files.
define layering-check
	@hits=$$(grep -lE '\#include <ghoti\.io/$2>' $3 2>/dev/null \
		| grep -vxF '$(LAYERING_EXEMPT)' || true); \
	if [ -n "$$hits" ]; then \
		printf "\033[0;31m\n### Tier $1 includes a higher tier's header ###\033[0m\n" >&2; \
		printf "%s\n" "$$hits" >&2; \
		printf "\nThe tier boundary is the dependency boundary: it is what lets image\n" >&2; \
		printf "draw a label without linking the shaper or scanning font directories.\n" >&2; \
		printf "See documentation/design.md section 4.\n" >&2; \
		exit 1; \
	fi

endef

check-layering: ## Fail if a lower tier includes a higher tier's header
	$(call layering-check,0,$(TIER0_FORBIDDEN),$(TIER0_FILES))
	$(call layering-check,1,$(TIER1_FORBIDDEN),$(TIER1_FILES))
	$(call layering-check,2,$(TIER2_FORBIDDEN),$(TIER2_FILES))
	$(call layering-check,4,$(TIER4_FORBIDDEN),$(TIER4_FILES))
	$(call layering-check,5,$(TIER5_FORBIDDEN),$(TIER5_FILES))
	$(call layering-check,W,$(TIERW_FORBIDDEN),$(TIERW_FILES))
	@printf "\033[0;32mNo tier includes a higher tier's header.\033[0m\n"


check-symbols: ## Fail if any exported symbol lacks the version namespace
check-symbols: $(APP_DIR)/$(TARGET)
ifeq ($(OS_NAME), Linux)
	@leaked=$$(nm -D --defined-only $(APP_DIR)/$(TARGET) \
		| awk '$$2 ~ /^[TDBR]$$/ {print $$3}' \
		| grep -v '^$(LIBVER_SYMBOL)_' | grep -v '^_' || true); \
	if [ -n "$$leaked" ]; then \
		printf "\033[0;31m\n### Exported symbols missing the $(LIBVER_SYMBOL)_ namespace ###\033[0m\n" >&2; \
		printf "%s\n" "$$leaked" >&2; \
		printf "\nEach needs a '#define <name> GHOTIIO_FONT(<name>)' line in namespace.h.\n" >&2; \
		printf "(Every exported symbol carries the library's namespace token.)\n" >&2; \
		exit 1; \
	fi
	@unexported=$$(find include -name '*.h' -exec awk '/^#if DOXYGEN/{d=1} d==0 && /^[a-z_][A-Za-z0-9_ ]*\**[[:space:]]*gfnt_[a-z0-9_]+[[:space:]]*\(/{print FILENAME": "$$0} /^#endif/{d=0}' {} + \
		| grep -vE 'typedef|static inline' || true); \
	if [ -n "$$unexported" ]; then \
		printf "\033[0;31m\n### Public declarations without GFNT_API ###\033[0m\n" >&2; \
		printf "%s\n" "$$unexported" >&2; \
		printf "\nThese are hidden in the shared library. The tests link the archive and\n" >&2; \
		printf "would not notice; a consumer gets an undefined reference.\n" >&2; \
		exit 1; \
	fi
	@split=$$(nm -D --undefined-only $(APP_DIR)/$(TARGET) \
		| awk '{print $$2}' | grep '^$(LIBVER_SYMBOL)_' || true); \
	if [ -n "$$split" ]; then \
		printf "\033[0;31m\n### Renamed but undefined - a split symbol ###\033[0m\n" >&2; \
		printf "%s\n" "$$split" >&2; \
		printf "\nA translation unit referenced the namespaced name while the one that\n" >&2; \
		printf "defines it did not see the rename - usually an internal header that\n" >&2; \
		printf "declares or defines something without including macros.h first.\n" >&2; \
		exit 1; \
	fi
	@nomacros=$$(find include src -name '*.h' \
		! -name 'libver.h' ! -name 'libver_gen.h' ! -name 'namespace.h' ! -name 'macros.h' \
		-exec grep -L '#include <ghoti.io/font/macros.h>' {} + || true); \
	if [ -n "$$nomacros" ]; then \
		printf "\033[0;31m\n### Headers that do not include macros.h ###\033[0m\n" >&2; \
		printf "%s\n" "$$nomacros" >&2; \
		printf "\nEvery header must include <ghoti.io/font/macros.h> before it declares\n" >&2; \
		printf "anything, so that the renames in namespace.h are already in effect. A\n" >&2; \
		printf "header that skips it can name a type before that type has been renamed,\n" >&2; \
		printf "producing two different types under one spelling.\n" >&2; \
		exit 1; \
	fi
	@badguards=$$(find include src -name '*.h' -exec awk 'FNR==1{d=0} !d && /^#ifndef/{print $$2; d=1}' {} + \
		| awk '$$1 !~ /^GHOTI_IO_GFNT_/ {print $$1}' || true); \
	if [ -n "$$badguards" ]; then \
		printf "\033[0;31m\n### Include guards with the wrong prefix ###\033[0m\n" >&2; \
		printf "%s\n" "$$badguards" >&2; \
		printf "\nGuards mirror the path: GHOTI_IO_GFNT_<PATH>_H. A guard without the\n" >&2; \
		printf "library token is one rename away from colliding with another library's.\n" >&2; \
		exit 1; \
	fi
	@dupguards=$$(find include src -name '*.h' -exec awk 'FNR==1{d=0} !d && /^#ifndef/{print $$2; d=1}' {} + \
		| sort | uniq -d || true); \
	if [ -n "$$dupguards" ]; then \
		printf "\033[0;31m\n### Headers sharing an include guard ###\033[0m\n" >&2; \
		printf "%s\n" "$$dupguards" >&2; \
		printf "\nTwo headers with one guard means whichever is included second is\n" >&2; \
		printf "silently empty. Guards mirror the path: GHOTI_IO_GFNT_<PATH>_H.\n" >&2; \
		exit 1; \
	fi
	@printf "\033[0;32mEvery exported symbol carries the $(LIBVER_SYMBOL)_ namespace.\033[0m\n"
	@printf "\033[0;32mEvery public declaration carries GFNT_API.\033[0m\n"
	@printf "\033[0;32mEvery header includes macros.h.\033[0m\n"
	@printf "\033[0;32mEvery include guard is unique and correctly prefixed.\033[0m\n"
else
	@printf "check-symbols: skipped (Linux only)\n"
endif

# The programs are a target beside the gates, not the recipe of `test`: make does not run the recipe of a target one of
# whose prerequisites failed, with -k either, so one failing gate used to leave every test program unrun. With `make -k
# test` the programs now run whatever a gate does, and `test` fails if either does. .WAIT keeps them after the gates under
# -j; a make older than 4.4 takes it for the empty target it is here.
.PHONY: run-tests .WAIT
.WAIT:

test: ## Make and run the unit tests
test: $(APP_DIR)/$(TARGET) $(TEST_EXECUTABLES) $(TEST_GATES) .WAIT run-tests

run-tests: $(APP_DIR)/$(TARGET) $(TEST_EXECUTABLES)
# Collecting the failures is what makes this a gate at all. Without it the loop ran every
# binary and discarded every exit status, so `make test` returned 0 whatever
# happened - a failing assertion, a segfault, a sanitizer abort. The failure
# was visible only as "[  FAILED  ]" text in the log, which meant anything
# scoring this target had to read the log, and a crash prints no such line at
# all. Measured before the fix: a deliberate EXPECT_EQ(1, 2) gave exit 0, and
# so did a null dereference. test-asan already had this; test and
# test-valgrind did not.
	@failed=""; \
	for test_exe in $(TEST_EXECUTABLES); do \
		test_name=$$(basename $$test_exe $(EXE_EXTENSION)); \
		printf "\033[0;30;43m\n"; \
		printf "############################\n"; \
		printf "### Running %s tests ###\n" "$$test_name"; \
		printf "############################"; \
		printf "\033[0m\n\n"; \
		LD_LIBRARY_PATH="$(TEST_LD_PATH)" $$test_exe --gtest_brief=1 || failed="$$failed $$test_name"; \
	done; \
	if [ -n "$$failed" ]; then printf '\n### Failing suites:%s ###\n' "$$failed" >&2; exit 1; fi

# The verdict is the **exit status**, not the parsed count, and the difference
# is not academic: a suite whose output this loop cannot parse - a binary that
# segfaults before gtest prints its summary, an abort under a sanitizer - gave
# num_tests=0, so the `failures=$$num_tests` fallback added zero to
# total_failed. The row printed FAIL, the TOTAL line printed PASS, and the
# target exited 0. Found by a planted defect in the rasteriser that crashed one
# suite: 8 tests failed, the suite's row said FAIL, and `make test-quiet`
# returned success. `any_failed` is now what decides, and the count is only
# what gets printed.
test-quiet: ## Run tests with minimal output (one line per test suite)
test-quiet: $(APP_DIR)/$(TARGET) $(TEST_EXECUTABLES)
	@total_tests=0; total_passed=0; total_failed=0; total_time=0; failed_suites=""; any_failed=0; \
	printf "\n\033[1;36m%-30s %8s %10s %s\033[0m\n" "Test Suite" "Tests" "Time" "Status"; \
	printf "\033[1;36m%-30s %8s %10s %s\033[0m\n" "------------------------------" "--------" "----------" "------"; \
	for test_exe in $(TEST_EXECUTABLES); do \
		test_name=$$(basename $$test_exe $(EXE_EXTENSION)); \
		output=$$(LD_LIBRARY_PATH="$(TEST_LD_PATH)" $$test_exe --gtest_brief=1 2>&1); \
		exit_code=$$?; \
		num_tests=$$(echo "$$output" | grep -oP '\[\s*=+\s*\]\s*\K\d+(?=\s+tests?)' | head -1); \
		time_ms=$$(echo "$$output" | grep -oP '\(\K\d+(?=\s*ms\s*total\))' | head -1); \
		[ -z "$$num_tests" ] && num_tests=0; \
		[ -z "$$time_ms" ] && time_ms=0; \
		total_tests=$$((total_tests + num_tests)); \
		total_time=$$((total_time + time_ms)); \
		if [ $$exit_code -eq 0 ]; then \
			total_passed=$$((total_passed + num_tests)); \
			printf "%-30s %8d %8dms \033[0;32mPASS\033[0m\n" "$$test_name" "$$num_tests" "$$time_ms"; \
		else \
			any_failed=1; \
			failures=$$(echo "$$output" | grep -oP '\[\s*FAILED\s*\]\s*\K\d+' | head -1); \
			[ -z "$$failures" ] && failures=$$num_tests; \
			[ "$$failures" -eq 0 ] && failures=1; \
			total_failed=$$((total_failed + failures)); \
			total_passed=$$((total_passed + num_tests - failures)); \
			printf "%-30s %8d %8dms \033[0;31mFAIL\033[0m (exit %d)\n" "$$test_name" "$$num_tests" "$$time_ms" "$$exit_code"; \
			failed_suites="$$failed_suites\n\033[0;31m=== $$test_name FAILURES ===\033[0m\n$$output\n"; \
		fi; \
	done; \
	printf "\033[1;36m%-30s %8s %10s %s\033[0m\n" "------------------------------" "--------" "----------" "------"; \
	if [ $$any_failed -eq 0 ]; then \
		printf "\033[0;32m%-30s %8d %6dms PASS\033[0m\n\n" "TOTAL" "$$total_tests" "$$total_time"; \
	else \
		printf "\033[0;31m%-30s %8d %6dms FAIL (%d failed)\033[0m\n" "TOTAL" "$$total_tests" "$$total_time" "$$total_failed"; \
		printf "$$failed_suites\n"; \
		exit 1; \
	fi

test-valgrind: ## Run all tests under valgrind (Linux only)
test-valgrind: $(APP_DIR)/$(TARGET) $(TEST_EXECUTABLES)
# VALGRIND_FLAGS carries --error-exitcode=1, so valgrind reports a leak or an
# invalid access in its status - and the loop used to discard it, along with
# the test binary's own. See the note on `test`.
ifeq ($(OS_NAME), Linux)
	@for test_exe in $(TEST_EXECUTABLES); do \
		test_name=$$(basename $$test_exe $(EXE_EXTENSION)); \
		printf "\033[0;30;43m\n"; \
		printf "############################\n"; \
		printf "### Running %s tests under Valgrind ###\n" "$$test_name"; \
		printf "############################"; \
		printf "\033[0m\n\n"; \
		LD_LIBRARY_PATH="$(TEST_LD_PATH)" valgrind $(VALGRIND_FLAGS) $$test_exe --gtest_brief=1 || exit 1; \
	done
else
	@printf "\033[0;31m\nValgrind is only available on Linux\n\033[0m\n"
	@exit 1
endif

# test-valgrind-quiet passes only when both the tests pass and Valgrind is
# clean, so a FAIL here can mean an assertion failure even with no leaks.
test-valgrind-quiet: ## Run tests under valgrind with minimal output (Linux only)
test-valgrind-quiet: $(APP_DIR)/$(TARGET) $(TEST_EXECUTABLES)
ifeq ($(OS_NAME), Linux)
	@total_tests=0; total_failed=0; total_time=0; failed_suites=""; \
	printf "\n\033[1;35m%-30s %8s %10s %s\033[0m\n" "Test Suite (Valgrind)" "Tests" "Time" "Status"; \
	printf "\033[1;35m%-30s %8s %10s %s\033[0m\n" "------------------------------" "--------" "----------" "------"; \
	for test_exe in $(TEST_EXECUTABLES); do \
		test_name=$$(basename $$test_exe $(EXE_EXTENSION)); \
		output=$$(LD_LIBRARY_PATH="$(TEST_LD_PATH)" valgrind $(VALGRIND_FLAGS) $$test_exe --gtest_brief=1 2>&1); \
		exit_code=$$?; \
		num_tests=$$(echo "$$output" | grep -oP '\[\s*=+\s*\]\s*\K\d+(?=\s+tests?)' | head -1); \
		time_ms=$$(echo "$$output" | grep -oP '\(\K\d+(?=\s*ms\s*total\))' | head -1); \
		[ -z "$$num_tests" ] && num_tests=0; \
		[ -z "$$time_ms" ] && time_ms=0; \
		total_tests=$$((total_tests + num_tests)); \
		total_time=$$((total_time + time_ms)); \
		has_leak=$$(echo "$$output" | grep -c "are definitely lost\|are indirectly lost\|are possibly lost" || true); \
		if [ $$exit_code -eq 0 ] && [ $$has_leak -eq 0 ]; then \
			printf "%-30s %8d %8dms \033[0;32mPASS\033[0m\n" "$$test_name" "$$num_tests" "$$time_ms"; \
		else \
			if [ $$has_leak -gt 0 ]; then status_msg="LEAK"; else status_msg="FAIL"; fi; \
			total_failed=$$((total_failed + 1)); \
			printf "%-30s %8d %8dms \033[0;31m%s\033[0m\n" "$$test_name" "$$num_tests" "$$time_ms" "$$status_msg"; \
			failed_suites="$$failed_suites\n\033[0;31m=== $$test_name FAILURES ===\033[0m\n$$output\n"; \
		fi; \
	done; \
	printf "\033[1;35m%-30s %8s %10s %s\033[0m\n" "------------------------------" "--------" "----------" "------"; \
	if [ $$total_failed -eq 0 ]; then \
		printf "\033[0;32m%-30s %8d %6dms PASS\033[0m\n\n" "TOTAL" "$$total_tests" "$$total_time"; \
	else \
		printf "\033[0;31m%-30s %8d %6dms FAIL (%d suites)\033[0m\n" "TOTAL" "$$total_tests" "$$total_time" "$$total_failed"; \
		printf "$$failed_suites\n"; \
		exit 1; \
	fi
else
	@printf "\033[0;31m\nValgrind is only available on Linux\n\033[0m\n"
	@exit 1
endif

####################################################################
# Sanitizer build (ASan + UBSan): separate build dir, run the test suite
####################################################################
# -fno-sanitize-recover: without it UBSan PRINTS a diagnostic and carries on,
# so the process still exits 0 and the suite reports clean over undefined
# behaviour it just described. A gate that cannot fail is not a gate.
#
# float-cast-overflow is named separately because GCC does NOT put it in the
# `undefined` group - and so `-fno-sanitize-recover=undefined` does not reach
# it either. Measured: a cast of 1e30 to int under `-fsanitize=undefined
# -fno-sanitize-recover=undefined` printed nothing and exited 0, and with this
# flag it reports. Converting a float that does not fit is undefined
# behaviour, this library does it wherever a numeric option lands in an
# integer field, and neither half of the gate was watching. The same reasoning
# does not extend to float-divide-by-zero, which IEEE defines.
UBSAN_CHECKS := undefined,float-cast-overflow
# The gate's own -O, pinned rather than inherited. ASAN_CFLAGS starts from
# $(CFLAGS), so without this the sanitizer tree silently tracks the release
# level - it is -O2 today because the release build is, and it would become
# -O3 the day that did, with nobody deciding it.
#
# The argument for inheriting is that strict-aliasing and signed-overflow
# assumptions are inert at -O0 and live at -O2, so a UB gate should run at the
# level that ships. That is true about the *optimiser* and says nothing about
# what the *sanitizer sees*, and the two weld into one sentence very easily.
# Work on text made that argument, measured it, and withdrew it. Measured
# again here on this library's own ASAN_CFLAGS, one defect per program so
# that halting at the first finding cannot hide a later one:
#
#                          -O1         -O2
#   heap-use-after-free    caught      caught
#   heap-buffer-overflow   caught      caught
#   stack-buffer-overflow  caught      caught
#   use-after-scope        caught      caught
#   signed overflow        caught      caught
#   float-cast overflow    caught      caught
#   strict aliasing        NOT caught  NOT caught
#
# Nothing the sanitizer can see depends on the level, so inheriting never
# bought the coverage the argument implied. The last row is the one that
# decides it: aliasing is the hazard the argument names, and no sanitizer in
# this toolchain reports it at any level - check-aliasing exists because of
# that, and it rejected the planted violation here at compile time, which is
# where that class has to be caught.
#
# use-after-scope was tested because the optimiser can dissolve the scope it
# depends on; it did not differ. That row is the reason to have measured
# rather than copied text's table.
#
# What pinning buys, both specific to this library. FUZZ_SAN is -O1, so the
# gate and the fuzzers now share one codegen and a fuzz artifact reproduces
# under test-asan without a level change in between. And the gate stops
# moving silently when the release level moves.
#
# For a trace that needs reading, `make test-asan BUILD=debug
# CUTIL_PC=ghoti.io-cutil-0` gives -O0. Trace quality is NOT the argument
# here: text measured the reports identical frame for frame and did not claim
# it, and neither does this.
ASAN_UBSAN_FLAGS := -fsanitize=address,$(UBSAN_CHECKS) -fno-sanitize-recover=$(UBSAN_CHECKS) -fno-omit-frame-pointer -g -O1
# The instrumented-coverage tree, kept apart from the release objects for the
# same reason the sanitizer ones are: a plain `make` must never be able to
# find an object built with flags it did not ask for.
COV_BUILD_DIR := ./build/$(BUILD)-cov

ASAN_BUILD_DIR := ./build/$(BUILD)-asan
ASAN_OBJ_DIR := $(ASAN_BUILD_DIR)/objects
ASAN_FLAGS_STAMP := $(ASAN_OBJ_DIR)/.flags
ASAN_APP_DIR := $(ASAN_BUILD_DIR)/apps

ASAN_LIBOBJECTS := $(patsubst src/%.c,$(ASAN_OBJ_DIR)/%.o,$(SOURCES))

# The ASan tree needs header dependencies as much as the release tree does,
# and did not have them. Adding a field to GFNT_Limits and running `make
# test-asan` reported "AddressSanitizer: unknown-crash ... in
# gfnt_limits_default": a struct written by new code into a buffer sized by
# old code, from objects that no longer matched the header. A clean rebuild
# passed. That is worse than a stale result, because the report names a
# source line and accuses working code.
#
# This sits HERE, after ASAN_LIBOBJECTS, and not with the release DEPFILES
# near the top. `:=` expands immediately, so up there ASAN_LIBOBJECTS is
# still empty and the list came out blank - which looks exactly like a
# working fix, since a no-op build is 0 either way. What tells them apart is
# editing a header and counting: 0 before, and every dependent object after.
ASAN_DEPFILES := $(ASAN_LIBOBJECTS:.o=.d) \
    $(foreach pair,$(TEST_PAIRS),$(ASAN_OBJ_DIR)/tests/$(basename $(notdir $(word 1,$(subst |, ,$(pair))))).d)
-include $(ASAN_DEPFILES)
ASAN_TARGET := $(BASE_NAME_PREFIX)-asan.$(LIB_EXTENSION)
ASAN_FONTLIBRARY := -L $(ASAN_APP_DIR) -l$(SUITE)-$(PROJECT)$(BRANCH)-asan

ASAN_CFLAGS := $(CFLAGS) $(ASAN_UBSAN_FLAGS) -DGFNT_BUILD -DGFNT_TEST_BUILD
ASAN_CXXFLAGS := $(CXXFLAGS) $(ASAN_UBSAN_FLAGS)
ASAN_LDFLAGS := $(LDFLAGS) $(ASAN_UBSAN_FLAGS)
ifeq ($(UNAME_S), Linux)
	ASAN_CFLAGS += -fPIC
endif

$(ASAN_OBJ_DIR)/%.o: src/%.c $(ASAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling (ASan+UBSan): $< ###\n"
	@mkdir -p $(@D)
	$(CC) $(ASAN_CFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(ASAN_APP_DIR)/$(ASAN_TARGET): $(ASAN_LIBOBJECTS)
	@printf "\n### Linking ASan+UBSan Font Library ###\n"
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) -shared -o $@ $^ $(ASAN_LDFLAGS) $(DEP_LIBS)

$(ASAN_OBJ_DIR)/tests/%.o: tests/%.cpp $(ASAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling ASan Test: $* ###\n"
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) $(INCLUDE) -Itests -DGFNT_TEST_DATA=\"$(TEST_DATA)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(ASAN_OBJ_DIR)/tests/%.o: tests/unit/%.cpp $(ASAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling ASan Test: $* ###\n"
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) $(INCLUDE) -Itests -DGFNT_TEST_DATA=\"$(TEST_DATA)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

define asan-test-executable-rule
ASAN_TEST_OBJ_$1 := $(ASAN_OBJ_DIR)/tests/$(basename $(notdir $1)).o

$(ASAN_APP_DIR)/$2$(EXE_EXTENSION): $$(ASAN_TEST_OBJ_$1) $(ASAN_APP_DIR)/$(ASAN_TARGET)
	@printf "\n### Linking ASan Test: $2 ###\n"
	@mkdir -p $$(@D)
	$(CXX) $(ASAN_CXXFLAGS) -o $$@ $$(ASAN_TEST_OBJ_$1) $(ASAN_LDFLAGS) $(ASAN_FONTLIBRARY) $(DEP_LIBS) $(TESTFLAGS)
endef

$(foreach pair,$(TEST_PAIRS),\
	$(eval $(call asan-test-executable-rule,$(word 1,$(subst |, ,$(pair))),$(word 2,$(subst |, ,$(pair))))))

ASAN_TEST_EXECUTABLES := $(addprefix $(ASAN_APP_DIR)/,$(addsuffix $(EXE_EXTENSION),$(TEST_NAMES)))

# ASan insists on being the first library loaded. A desktop session that sets
# LD_PRELOAD for its own reasons (libgtk3-nocsd, for instance) puts something
# ahead of it and every sanitized binary refuses to start, so put the runtime
# back in front rather than discarding whatever the user had set.
ASAN_RUNTIME := $(shell $(CC) -print-file-name=libasan.so 2>/dev/null)

test-asan: ## Build with ASan+UBSan and run the test suite
test-asan: $(ASAN_TEST_EXECUTABLES)
	@for test_exe in $(ASAN_TEST_EXECUTABLES); do \
		test_name=$$(basename $$test_exe $(EXE_EXTENSION)); \
		printf "\033[0;30;43m\n### Running %s (ASan+UBSan) ###\033[0m\n\n" "$$test_name"; \
		LD_PRELOAD="$(ASAN_RUNTIME)$${LD_PRELOAD:+:$$LD_PRELOAD}" \
		LD_LIBRARY_PATH="$(ASAN_APP_DIR):$(LIB_INSTALL_PATH)/$(SUITE)" \
			$$test_exe --gtest_brief=1 || exit 1; \
	done
	@printf "\033[0;32m\nASan+UBSan suite clean.\033[0m\n"

# The ASan tree is built with its own flags (-O1 and the instrumentation), and
# with -Werror a warning that only those flags raise fails test-asan while
# `make test` passes; that goes unseen until someone runs test-asan, because
# nothing else builds the tree. So `make test` builds every ASan+UBSan test
# program, library objects and test objects and the link, without running
# them: running is test-asan's job. Linux only, where the sanitizer is part of
# the toolchain.
check-sanitizer-build: ## Fail if the ASan+UBSan test programs stop building
ifeq ($(OS_NAME), Linux)
check-sanitizer-build: $(ASAN_TEST_EXECUTABLES)
	@printf 'The ASan+UBSan test programs build.\n'
else
	@printf 'check-sanitizer-build: skipped (Linux only)\n'
endif

####################################################################
# Fuzzing (libFuzzer)
####################################################################
#
# The library is rebuilt with -fsanitize=fuzzer-no-link rather than linking the
# ordinary shared library. That matters: libFuzzer steers its mutations by the
# coverage it observes, and a harness linked against an uninstrumented library
# sees none of the parser's branches, which leaves it generating random input
# rather than exploring the format.
FUZZ_CC ?= clang
FUZZ_CXX ?= clang++
FUZZ_CC_OK := $(shell which $(FUZZ_CC) 2>/dev/null)
# -fstrict-aliasing is named here for the same reason it is named in CFLAGS,
# and it is a no-op today rather than a fix. This line does not read CFLAGS,
# so without it the fuzz tree's aliasing assumption would be whatever the
# fuzzing compiler happens to default to - and that default is not the same
# as gcc's. Measured, clang 19.1.7: the assumption is already on at -O1 and
# -O2 and off at -O0, where gcc has it off until -O2, so naming it changes
# none of the 9 fuzz objects. That zero is controlled: the same comparison on
# an aliasing-sensitive file at clang -O1 does produce different objects.
#
# It stays because the alternative is a tree whose codegen assumption is
# inherited from a compiler default, differs between the two compilers this
# Makefile can use, and is invisible on the command line. The warning half is
# deliberately absent: this line carries -w, so the fuzz tree reports nothing
# and is not a warning gate. Matching the assumption is the point; matching
# the diagnostics is not.
# -fno-sanitize-recover, as in ASAN_UBSAN_FLAGS: without it a finding of UBSan's
# is a line in the log of a run that passes.
FUZZ_SAN := -fsanitize=address,$(UBSAN_CHECKS) -fno-sanitize-recover=$(UBSAN_CHECKS) -fno-omit-frame-pointer -g -O1 -fstrict-aliasing
FUZZ_LIB_FLAGS := $(FUZZ_SAN) -fsanitize=fuzzer-no-link
FUZZ_BIN_FLAGS := $(FUZZ_SAN) -fsanitize=fuzzer
FUZZ_DIR := $(BUILD_DIR)/fuzz
FUZZ_OBJ_DIR := $(FUZZ_DIR)/objects
FUZZ_FLAGS_STAMP := $(FUZZ_OBJ_DIR)/.flags
FUZZ_APP_DIR := $(FUZZ_DIR)/apps
FUZZ_OBJECTS := $(patsubst src/%.c,$(FUZZ_OBJ_DIR)/%.o,$(SOURCES))
FUZZ_CORPUS := tests/fuzz/corpus

# A smoke-test length by default; for a real campaign: make fuzz FUZZ_TIME=3600
FUZZ_TIME ?= 60

$(FUZZ_OBJ_DIR)/%.o: src/%.c $(FUZZ_FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	@$(FUZZ_CC) $(FUZZ_LIB_FLAGS) -std=c17 -w $(INCLUDE) -c $< -o $@ \
		-MMD -MP -MF $(@:.o=.d)

# The fuzz tree needs these as much as the release and ASan trees do, and did not
# have them. A **header** change therefore rebuilt only the objects whose own .c
# file had changed, so one binary was linked from two layouts of the same struct:
# adding two fields to GFNT_Limits and running `make fuzz-run-cff` reported
# "AddressSanitizer: stack-buffer-overflow in gfnt_limits_default" on the fourth
# unit, which reads as a defect in the library and was a function writing 18
# fields into a local declared by an object compiled when there were 16. That is
# worse than a stale result, because the report names a source line and accuses
# working code - and a fuzzer's crash artifact makes it look reproducible.
FUZZ_DEPFILES := $(FUZZ_OBJECTS:.o=.d)
-include $(FUZZ_DEPFILES)

# $1 = harness basename (fuzz_obj), $2 = target suffix (obj)
define fuzz-rule
fuzz-$2: ## Build the $2 fuzz harness (requires clang)
fuzz-$2: $$(FUZZ_APP_DIR)/$1

$$(FUZZ_APP_DIR)/$1: tests/fuzz/$1.cpp $$(FUZZ_OBJECTS) $$(FUZZ_FLAGS_STAMP)
	@if [ -z "$$(FUZZ_CC_OK)" ]; then \
		echo "fuzzing requires $$(FUZZ_CXX); install clang or set FUZZ_CC/FUZZ_CXX"; \
		exit 1; \
	fi
	@mkdir -p $$(@D) $$(FUZZ_CORPUS)/$2
	@printf "\n### Building fuzz harness: $1 ###\n"
	$$(FUZZ_CXX) $$(FUZZ_BIN_FLAGS) -std=c++20 -w $$(INCLUDE) \
		-o $$@ $$< $$(FUZZ_OBJECTS) $(DEP_LIBS)

fuzz-run-$2: ## Run the $2 fuzzer for $$(FUZZ_TIME) seconds
fuzz-run-$2: $$(FUZZ_APP_DIR)/$1
	@mkdir -p $$(FUZZ_CORPUS)/$2
	@printf "\n### Fuzzing $2 for $$(FUZZ_TIME)s ###\n"
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" $$(FUZZ_APP_DIR)/$1 $$(FUZZ_CORPUS)/$2 \
		-max_total_time=$$(FUZZ_TIME) -print_final_stats=1
endef

# One harness per container and per table family, each with the options byte
# driving GFNT_Limits (documentation/design.md section 14.2). fuzz_sfnt takes a
# whole font; fuzz_cmap takes a cmap table and the harness wraps a font around
# it, so the fuzzer does not spend its budget rediscovering the directory.
#
# fuzz_glyf takes a `loca` and a `glyf` together, because the interesting
# inputs are in the *relationship* between them - an entry running backwards, an
# entry past the end, a description truncated mid-flag-stream - and a fuzzer
# given only one of the two has to rediscover the other.
#
# fuzz_raster takes no font at all: the rasteriser has no bytes of its own, so
# the input is read as a list of points and tags. Reaching it through a font
# would mean every interesting shape had to be a font first, and the shapes that
# break a scan converter are degenerate rather than malformed.
# fuzz_hint takes a version, a size and the three programs of a TrueType font, and hints a simple
# glyph and a composite in a tolerant context and a strict one. It checks what no sanitizer sees: a
# hinted glyph has the points the glyph has, one that was not hinted is the unhinted one, a strict
# context never calls a program that went wrong hinted, and asking twice gives one answer.
$(eval $(call fuzz-rule,fuzz_hint,hint))
$(eval $(call fuzz-rule,fuzz_sfnt,sfnt))
$(eval $(call fuzz-rule,fuzz_cmap,cmap))
$(eval $(call fuzz-rule,fuzz_glyf,glyf))
$(eval $(call fuzz-rule,fuzz_raster,raster))
# fuzz_gvar takes a whole `gvar` table and reads it against a fixed set of glyphs at
# a location the input chooses, because what the table has to survive is its own
# offsets: a glyph's range, a tuple header's size, a packed list's run length, a
# point number past the glyph. It checks two properties and not only that nothing
# crashes - an outline at a location has the points and contours the default has,
# and a variation that moves nothing draws the default - which no sanitizer sees.
# fuzz_variation takes `fvar` and `avar` together, for fuzz_glyf's reason: the
# inputs that matter are in the relationship between the two tables.
$(eval $(call fuzz-rule,fuzz_gvar,gvar))
$(eval $(call fuzz-rule,fuzz_variation,variation))
# fuzz_metvar takes `HVAR` and `MVAR` together, for the same reason: both read one
# item variation store, and what it has to survive is its own offsets. It checks
# that a variation that moves nothing is the default instance and that asking twice
# gives one answer, which is what a metric - a number nobody can see is wrong -
# needs and what no sanitizer sees.
$(eval $(call fuzz-rule,fuzz_metvar,metvar))
# fuzz_vartables takes the four tables that name or vary a font without moving a
# point - `STAT`, `FeatureVariations`, `cvt `/`cvar` and a version 2 `avar` - one at
# a time, the options byte choosing which. They are read in place on every call, so
# the properties it checks are the ones that only hold if nothing is kept: asking
# twice answers once, a count agrees with a listing, and a location that moves
# nothing returns the table's own values.
$(eval $(call fuzz-rule,fuzz_vartables,vartables))
# fuzz_shape takes `GSUB`, `GPOS` and `GDEF` together and shapes a run of text
# with them, because what a lookup has to survive is the relationship between the
# three: a coverage that names a glyph the font lacks, a mark class that decides
# which glyphs a lookup skips, a nested lookup index past the end of the list. It
# checks that asking twice gives one answer, that every cluster is a position in
# the text and runs in one direction, and that a run never outgrows the limit.
$(eval $(call fuzz-rule,fuzz_shape,shape))
# fuzz_subset takes a whole font and an options byte, and checks that every subset it
# manages to make loads again.
$(eval $(call fuzz-rule,fuzz_subset,subset))
# fuzz_fontset takes the body of a serialised font set and adds the magic and the checksum itself,
# since a checksum is what a fuzzer cannot write; it checks that what is read is a fixed point of
# writing.
$(eval $(call fuzz-rule,fuzz_fontset,fontset))
# fuzz_svg takes a whole `SVG ` table after an options byte and runs every reader of it.
$(eval $(call fuzz-rule,fuzz_svg,svg))
# fuzz_cff takes the whole `CFF ` table, because a CFF is a nest of offsets that
# point at each other - the Top DICT at the charset and the CharStrings INDEX, the
# Private DICT at its local subroutines *relative to itself* - and a fuzzer given
# one structure cannot write the offset that reaches another.
#
# fuzz_charstring takes no font at all, for fuzz_raster's reason: a charstring is
# a program, what breaks an interpreter is a program, and reaching it through a
# container would mean every interesting program had to be a valid font first. It
# runs both languages over every input, because 255 introduces a 16.16 in one and
# an integer in the other - the same bytes are two programs.
$(eval $(call fuzz-rule,fuzz_cff,cff))
# fuzz_cff2 takes the whole `CFF2` table, for fuzz_cff's reason, and draws every glyph
# at a spread of locations because what a CFF2 adds is `blend`: deltas scaled by
# region scalars read from a store the table carries. It checks that asking twice
# gives one answer and that a location that moves nothing is the default instance.
$(eval $(call fuzz-rule,fuzz_cff2,cff2))
$(eval $(call fuzz-rule,fuzz_charstring,charstring))
# fuzz_type1 takes the whole file, unaltered, which no other harness here does.
# It has to: a Type 1 font's bytes are *computed* before any parser sees them -
# PFB segment framing or a hex decode, then an eexec decryption - so the input
# steers a decryptor and a tokeniser, and the PostScript the scanner walks is not
# a subrange of the file at all. A harness handed the decrypted program would test
# the half of this container that is not the interesting half.
$(eval $(call fuzz-rule,fuzz_type1,type1))
# fuzz_bitmap takes the whole file too, and covers all four containers in one
# harness rather than four. The probe order is part of what is under test: which
# container claims an input is a decision a malformed file can steer, and four
# harnesses would each test a parser and none of them that. Every number that
# sizes an allocation in these formats comes out of the file with no directory to
# check it against, and the rows are then rewritten - bits reversed, bytes swapped
# within a scan unit - so the bytes the normaliser walks are not a subrange of the
# input either.
$(eval $(call fuzz-rule,fuzz_bitmap,bitmap))
$(eval $(call fuzz-rule,fuzz_scene,scene))
# fuzz_instance takes a location and a variable font, and checks that the static instance written loads again.
$(eval $(call fuzz-rule,fuzz_instance,instance))
# fuzz_face takes a whole font and asks it everything the harnesses above do not - `MATH`, `COLR`, names, codes, CIDs,
# strike images - loaded in the ordinary way or as a damaged font, and hands it to every writer.
$(eval $(call fuzz-rule,fuzz_face,face))
$(eval $(call fuzz-rule,fuzz_afm,afm))
# fuzz_scan takes an X11 index and a font file, writes both to a directory of its own, and scans it: `fonts.dir` and
# `fonts.alias`, the record made of a font, matching, and the fallback that opens the faces again.
$(eval $(call fuzz-rule,fuzz_scan,scan))

FUZZERS := sfnt cmap glyf raster cff cff2 charstring type1 bitmap gvar variation metvar vartables shape subset fontset svg scene \
	hint instance face afm scan

fuzz: ## Build and run every fuzzer for $(FUZZ_TIME) seconds each
fuzz: $(addprefix fuzz-run-,$(FUZZERS))

fuzz-clean: ## Remove the fuzz build (keeps the corpus)
	-@rm -rf $(FUZZ_DIR)

####################################################################
# Install / uninstall
####################################################################

# Where the loader configuration fragment is written. Kept overridable so a
# staged or user-prefix install has somewhere to write it.
LDCONF_INSTALL_PATH ?= /etc/ld.so.conf.d

# What goes in the .pc Requires: field. Built from the same variables the
# compile uses, so a dependency on another branch cannot be named one way for
# the build and another way for consumers.
PC_REQUIRES := $(CUTIL_PC) $(SECURITY_PC) $(COMPRESS_PC) $(UNICODE_PC) $(IMAGE_PC) $(MATH_PC) $(SHAPE_GEOMETRY_PC) $(SHAPE_SCENE_PC) $(SHAPE_CPU_PC)

# Where this project's own .pc file is installed.
PKGCONFIG_INSTALL_PATH ?= $(PC_INSTALL_PATH)


# The license texts and third-party notices, installed with the library.
INSTALL_DOCS := COPYING COPYING.LESSER NOTICE
DOC_INSTALL_PATH ?= $(patsubst %/include,%/share,$(INCLUDE_INSTALL_PATH))/doc/$(SUITE)/$(PROJECT)$(BRANCH)

check-install-docs: ## Fail if install would leave a license or notice file behind
	@missing="$(filter-out $(INSTALL_DOCS),$(wildcard COPYING* NOTICE* THIRD_PARTY*))"; \
	if [ -n "$$missing" ]; then echo "check-install-docs: not in INSTALL_DOCS: $$missing"; exit 1; fi
	@$(MAKE) --no-print-directory -n -o all install | grep -F 'cp $(INSTALL_DOCS) $(DOC_INSTALL_PATH)/' >/dev/null || \
		{ echo "check-install-docs: install does not copy $(INSTALL_DOCS)"; exit 1; }

test: check-install-docs
.PHONY: check-install-docs

install: ## Install the library globally, requires sudo
# Depends on all: install used to copy whatever happened to be in the build
# directory, so it could install a stale artifact or fail outright on a clean
# tree.
install: all
	# Installing the shared library.
	@mkdir -p $(LIB_INSTALL_PATH)/$(SUITE)
ifeq ($(OS_NAME), Linux)
	@cp $(APP_DIR)/$(TARGET) $(LIB_INSTALL_PATH)/$(SUITE)/
	@ln -f -s $(TARGET) $(LIB_INSTALL_PATH)/$(SUITE)/$(SO_NAME)
	@ln -f -s $(SO_NAME) $(LIB_INSTALL_PATH)/$(SUITE)/$(BASE_NAME)
	# Installing the ld configuration file.
	@if [ -n "$(LDCONF_INSTALL_PATH)" ]; then mkdir -p $(LDCONF_INSTALL_PATH); fi
	@if [ -n "$(LDCONF_INSTALL_PATH)" ]; then echo "$(LIB_INSTALL_PATH)/$(SUITE)" > $(LDCONF_INSTALL_PATH)/$(SUITE)-$(PROJECT)$(BRANCH).conf; fi
endif
ifeq ($(OS_NAME), Windows)
# The .dll goes in bin/, where the loader finds it once that directory is on
# PATH - Windows has no rpath. The import library goes where the .pc's -L
# points, lib/$(SUITE)/, as the .so does on Linux; in lib/ no -L named it.
	@mkdir -p $(BIN_INSTALL_PATH) $(LIB_INSTALL_PATH)/$(SUITE)
	@cp $(APP_DIR)/$(TARGET).a $(LIB_INSTALL_PATH)/$(SUITE)/
	@cp $(APP_DIR)/$(TARGET) $(BIN_INSTALL_PATH)/
endif
	# Installing the headers.
	# Removed first: this directory is owned entirely by this project and
	# branch, and copying over the top of it would leave headers behind that
	# have since been renamed or deleted.
	@rm -rf $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)
	@mkdir -p $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)
	@if [ -d include/ghoti.io ]; then \
		cp -r include/ghoti.io $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)/ ; \
	fi
	@if [ -d $(GEN_DIR)/ghoti.io ]; then \
		cp -r $(GEN_DIR)/ghoti.io $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)/ ; \
	fi
	# Installing the pkg-config files.
	@mkdir -p $(PKGCONFIG_INSTALL_PATH)
	@cat pkgconfig/$(SUITE)-$(PROJECT).pc | sed 's/(SUITE)/$(SUITE)/g; s/(PROJECT)/$(PROJECT)/g; s/(BRANCH)/$(BRANCH)/g; s/(VERSION)/$(VERSION)/g; s|(PC_LIB_DIR)|$(PC_LIB_DIR)|g; s|(PC_INCLUDE_DIR)|$(PC_INCLUDE_DIR)|g; s|(REQUIRES)|$(PC_REQUIRES)|g' > $(PKGCONFIG_INSTALL_PATH)/$(SUITE)-$(PROJECT)$(BRANCH).pc
	@mkdir -p $(DOC_INSTALL_PATH)
	@cp $(INSTALL_DOCS) $(DOC_INSTALL_PATH)/
ifeq ($(OS_NAME), Linux)
	@if [ -n "$(LDCONF_INSTALL_PATH)" ]; then ldconfig >> /dev/null 2>&1; fi
endif
	@echo "Ghoti.io $(PROJECT)$(BRANCH) installed"

uninstall: ## Delete the globally-installed files.  Requires sudo.
	@rm -rf $(DOC_INSTALL_PATH)
ifeq ($(OS_NAME), Linux)
	@rm -f $(LIB_INSTALL_PATH)/$(SUITE)/$(BASE_NAME)*
	@rm -f $(LDCONF_INSTALL_PATH)/$(SUITE)-$(PROJECT)$(BRANCH).conf
endif
ifeq ($(OS_NAME), Windows)
	@rm -f $(LIB_INSTALL_PATH)/$(SUITE)/$(TARGET).a
	@rm -f $(BIN_INSTALL_PATH)/$(TARGET)
endif
	@rm -rf $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)
	@rm -f $(PKGCONFIG_INSTALL_PATH)/$(SUITE)-$(PROJECT)$(BRANCH).pc
	@rmdir --ignore-fail-on-non-empty $(INCLUDE_INSTALL_PATH)/$(SUITE)
	@rmdir --ignore-fail-on-non-empty $(LIB_INSTALL_PATH)/$(SUITE)
ifeq ($(OS_NAME), Linux)
	@if [ -n "$(LDCONF_INSTALL_PATH)" ]; then ldconfig >> /dev/null 2>&1; fi
endif
	@echo "Ghoti.io $(PROJECT)$(BRANCH) has been uninstalled"

debug: ## Build the project in DEBUG mode
	make all BUILD=debug

install-debug: ## Install the DEBUG library globally, requires sudo
	make install BUILD=debug

uninstall-debug: ## Delete the DEBUG globally-installed files.  Requires sudo.
	make uninstall BUILD=debug

test-debug: ## Make and run the Unit tests in DEBUG mode
	make test BUILD=debug

test-valgrind-debug: ## Run all tests under valgrind in DEBUG mode (Linux only)
	make test-valgrind BUILD=debug

watch-debug: ## Watch the file directory for changes and compile the target in DEBUG mode
	make watch BUILD=debug

test-watch-debug: ## Watch the file directory for changes and run the unit tests in DEBUG mode
	make test-watch BUILD=debug

docs: ## Generate the documentation in the ./docs subdirectory
	doxygen

docs-pdf: docs ## Generate the documentation as a pdf, at ./docs/(SUITE)-(PROJECT)(BRANCH).pdf
	cd ./docs/latex/ && make
	mv -f ./docs/latex/refman.pdf ./docs/$(SUITE)-$(PROJECT)$(BRANCH)-docs.pdf

cloc: ## Count the lines of code used in the project
	cloc src include tests Makefile

coverage: ## Build instrumented, run the tests, and report line coverage
# The instrumented build has a tree of its own, the way the sanitizer builds
# do, and that is the whole of the safety here. It used to share the ordinary
# object tree and clean before and after, which works right up until somebody
# runs the instrumented build by hand instead of through this target.
#
# What happens then is worth spelling out, because the obvious check says the
# tree is fine. The --coverage objects stay behind carrying undefined
# __gcov_* references, but the .so built alongside them was linked WITH
# --coverage, so it resolves them and `nm -D --undefined-only` reports it
# clean. Nothing looks wrong. The contamination is latent in the objects: a
# later plain `make` finds them newer than their sources, does not rebuild
# them, and the first time it has any reason to RELINK it produces a .so with
# three undefined gcov symbols. Installing that breaks the link of every
# downstream library.
#
# That happened. It broke a shared install prefix and was
# found by a dependent project failing to link, not by anything here - measured
# afterwards: instrumented object 3 gcov refs, the .so beside it 0, the same
# .so after a relink 3.
#
# So this is no longer a rule to remember. The release tree is not touched at
# all, there is nothing to clean up afterwards, and the hand-rolled shortcut
# that caused it - wanting the .gcov files, which this target used to destroy
# on its way out - no longer needs taking.
#
# The .gcda counters are removed first rather than the objects: gcov merges
# profiles across runs, so a stale one from a previous source revision reports
# against lines that have moved. The objects themselves are make's business.
	@rm -rf $(COV_BUILD_DIR)/objects/*.gcda \
		$(COV_BUILD_DIR)/objects/*/*.gcda 2> /dev/null || true
# TEST_GATES is cleared because --coverage links the gcov runtime, which
# exports mangle_path. check-symbols is right to reject that in a shipping
# build and wrong to reject it here, and it made this target fail before it
# ever produced a report.
# -fprofile-update=atomic because one suite uses threads. GCC's default
# (`single`) increments the counters without synchronisation, and the report then
# does not merely lose counts - it invents them. Measured: with the default,
# `gfnt_table_cached()`'s argument-validation `return GFNT_ERR_INVALID` was
# reported as executed 12 times by one run of the suite and not at all by the
# next, and as 16 and then 14 by two runs of testMetrics on its own - while no
# caller in the library can pass that function a null argument at all, every
# accessor having guarded its own first. The same function's counts were
# internally impossible, which is the tell: a line after an `if` counted higher
# than the `if` itself, in a function with no loop. With atomic counters that
# line reads as unexecuted, the condition lines agree, and two runs give the
# same 241 unexecuted lines.
#
# So the point of the flag is not accuracy in the aggregate: it is that a line
# nothing reaches must report zero, because "unexecuted" is the only thing this
# report is read for.
	@status=0; \
	$(MAKE) --no-print-directory test TEST_GATES= \
		BUILD_DIR=$(COV_BUILD_DIR) \
		EXTRA_CFLAGS="--coverage -O0 -fprofile-update=atomic" \
		EXTRA_CXXFLAGS="-DGFNT_TEST_COVERAGE" \
		EXTRA_LDFLAGS="--coverage" > /dev/null || status=$$?; \
	if [ $$status -eq 0 ]; then \
		tools/coverage.sh $(COV_BUILD_DIR)/objects || status=$$?; \
	else \
		printf "coverage: the instrumented test run failed; no report\n" >&2; \
	fi; \
	exit $$status

clean: ## Remove all contents of the build directories.
	-@rm -rvf $(COV_BUILD_DIR)
	-@rm -rvf $(OBJ_DIR)/*
	-@rm -rvf $(APP_DIR)/*
	-@rm -rvf $(GEN_DIR)/*
	-@rm -rvf $(ASAN_BUILD_DIR)

help: ## Display this help
	@grep -E '^[ a-zA-Z_-]+:.*?## .*$$' Makefile | sort | sed 's/\\([^:]*\\):.*## \\(.*\\)/\\1:\\2/' | awk -F: '{printf "%-20s %s\n", $$1, $$2}' | sed "s/(SUITE)/$(SUITE)/g; s/(PROJECT)/$(PROJECT)/g; s/(BRANCH)/$(BRANCH)/g"


####################################################################
# Flag stamps
####################################################################
# Each build tree carries the flag string it was built with. The stamp is
# rewritten only when that string differs -- written to a scratch file,
# compared, moved into place only on a difference -- so its mtime moves on a
# flag change and on nothing else. The object rules above depend on it.
#
# This replaces listing `Makefile` as a prerequisite, which was too broad (a
# comment-only edit recompiled everything) and too narrow (a command-line
# override such as `make EXTRA_CFLAGS=-O2` changes no file's mtime and so was
# invisible).
#
# These rules sit at the end of the file for two reasons. A rule's target
# expands when make reads the line, so a stamp rule above its own OBJ_DIR
# definition has an empty target: not an error, just a rule that silently does
# not exist. And the first target in a makefile is the default goal, so a stamp
# rule above `all:` makes a bare `make` build the stamp and nothing else.
# Each stamp must record the variables its own recipes expand, not the ones
# they are derived from. The release stamp recorded $(CFLAGS) while the
# library objects compile with $(LIB_CFLAGS); changing a flag that lives only
# in LIB_CFLAGS -- -fvisibility=hidden, -DGFNT_BUILD -- moved no recorded
# string and rebuilt nothing. Measured before the fix: 0 compiles, where
# naming Makefile as a prerequisite had rebuilt all 10. That is strictly
# worse than having no stamp, because a rebuild that does not happen looks
# exactly like a build that was already current.
#
# The compiler belongs in the string too. `make CC=clang` is a command-line
# override that changes every object and no file's mtime, which is precisely
# the case these stamps exist for.
#
# The check is mechanical, and check-stamps.py runs it: for each rule guarded
# by a stamp, every $(VAR) its recipe expands must appear in that stamp.
.PHONY: force-flags

$(FLAGS_STAMP): force-flags
	@mkdir -p $(@D)
	@printf '%s\n' '$(CC) $(CXX) $(LIB_CFLAGS) $(CFLAGS) $(CXXFLAGS) $(LDFLAGS) $(INCLUDE) $(TEST_DATA) $(FONTLIBRARY) $(DEP_LIBS) $(TESTFLAGS) $(TEST_LDFLAGS) $(LIB_AS_NEEDED) $(OS_SPECIFIC_LIBRARY_NAME_FLAG)' > $@.new
	@cmp -s $@.new $@ 2>/dev/null && rm -f $@.new || mv -f $@.new $@

$(ASAN_FLAGS_STAMP): force-flags
	@mkdir -p $(@D)
	@printf '%s\n' '$(CC) $(CXX) $(ASAN_CFLAGS) $(ASAN_CXXFLAGS) $(ASAN_LDFLAGS) $(INCLUDE) $(TEST_DATA) $(ASAN_FONTLIBRARY) $(DEP_LIBS) $(TESTFLAGS)' > $@.new
	@cmp -s $@.new $@ 2>/dev/null && rm -f $@.new || mv -f $@.new $@

$(FUZZ_FLAGS_STAMP): force-flags
	@mkdir -p $(@D)
	@printf '%s\n' '$(FUZZ_CC) $(FUZZ_CXX) $(FUZZ_SAN) $(FUZZ_LIB_FLAGS) $(FUZZ_BIN_FLAGS) $(INCLUDE) $(DEP_LIBS)' > $@.new
	@cmp -s $@.new $@ 2>/dev/null && rm -f $@.new || mv -f $@.new $@


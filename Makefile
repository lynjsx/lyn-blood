# Lyn for Blood: make, make test, make clean. Needs a C compiler, SQLite and exactly Blood 0.0.25 (see README.md)
CC        ?= cc
BLOOD     ?= blood
UNAME_S   := $(shell uname -s)
SDK_INC   := $(shell xcrun --show-sdk-path 2>/dev/null)/usr/include
CFLAGS    := -O2 -std=c11 -Wall -Wextra -Werror=implicit-function-declaration -Wno-unused-parameter -fPIC -Iserver $(if $(wildcard $(SDK_INC)/sqlite3.h),-I$(SDK_INC),)
CFLAGS    += $(shell echo 'int x;' | $(CC) -Werror -Wno-format-truncation -xc -c -o /dev/null - 2>/dev/null && echo -Wno-format-truncation)
C_OBJS    := $(patsubst server/%.c,build/obj/%.o,$(wildcard server/*.c)) build/obj/lyn_runtime_files.o
C_HDRS    := $(wildcard server/*.h)
CARRIED   := $(sort $(shell find runtime/dist runtime/new runtime/make runtime/ui runtime/port sdk/lyn testing sdk/bridge.c -type f ! -name .DS_Store))
COMPILER  := $(filter-out %_tests.blood,$(wildcard compiler/*.blood)) compiler/bridge.c
LIBS      := -lsqlite3 -lm -lpthread $(if $(filter Darwin,$(UNAME_S)),,-ldl)

.PHONY: all test clean blood

all: bin/lynb

build/obj:
	@mkdir -p build/obj bin

# Blood is a preview that changes from day to day: another version may not build this
build/blood-version: Makefile | build/obj
	@v=$$($(BLOOD) -V 2>/dev/null); case "$$v" in *0.0.25*) echo "$$v" > $@ ;; *) echo "Lyn needs exactly Blood 0.0.25, and here is: $${v:-none}. README.md says where it is from" >&2; exit 1 ;; esac

build/obj/%.o: server/%.c $(C_HDRS) | build/obj
	$(CC) $(CFLAGS) -c $< -o $@

build/embed: tools/embed.c | build/obj
	$(CC) -O2 -std=c11 -Wall -Wextra $< -o $@

build/obj/lyn_runtime_files.c: build/embed $(CARRIED)
	./build/embed $(CARRIED) > $@.tmp && mv $@.tmp $@

build/obj/lyn_runtime_files.o: build/obj/lyn_runtime_files.c server/lyn_runtime_files.h
	$(CC) $(CFLAGS) -c $< -o $@

build/liblynbc.a: $(COMPILER) build/blood-version
	cd compiler && $(BLOOD) build lynbc --emit staticlib -o ../$@

bin/lynb: $(C_OBJS) build/liblynbc.a
	$(CC) -o $@ $(C_OBJS) build/liblynbc.a $(LIBS)

test: all
	@node tests/run.mjs

clean:
	rm -rf build bin

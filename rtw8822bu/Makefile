# rtw8822bu.class - build inside amigadev/m68k-amigaos-gcc:with-make (see build.sh)
SHELL := /bin/sh
MAKEFLAGS += --no-builtin-rules
.SUFFIXES:
.DELETE_ON_ERROR:

POSEIDON_SDK ?= /sdk
MUI_SDK      ?= /root/build/mui/SDK/MUI/C
CC    := m68k-amigaos-gcc
STRIP := m68k-amigaos-strip
PYTHON ?= python3

NAME  := rtw8822bu
BUILD := build
GEN   := $(BUILD)/generated
OBJ   := $(BUILD)/obj
SRCS  := class config gui dev hal_usb mac fw macinit phy channel h2c scan rx tx station sec wpa crypto power dig tables_8822b efuse probe diag led

CFLAGS := -O2 -m68020-60 -mtune=68030 -noixemul -fshort-enums -MMD -MP \
	-Wall -Wno-pointer-sign -Wno-unused-function -Wno-int-conversion \
	-D__amigaos3__ -D__USE_SYSBASE -DPOSEIDON_BASE_NAME=ps \
	-DPOSEIDON_OS3_CLASS_STARTUP \
	-include $(POSEIDON_SDK)/support/os3/compat.h \
	-I$(POSEIDON_SDK)/support/os3/include \
	-I$(POSEIDON_SDK)/build/sdk/include \
	-Isrc -Iinclude \
	-idirafter $(MUI_SDK)/include \
	-DLC_LIBDEFS_FILE=\"$(abspath $(GEN)/$(NAME)_libdefs.h)\" $(EXTRA_CFLAGS)

LIBDEFS := $(GEN)/$(NAME)_libdefs.h
OBJS    := $(addprefix $(OBJ)/,$(addsuffix .o,$(SRCS))) $(OBJ)/class_startup.o $(OBJ)/debug_stubs.o \
	   $(OBJ)/mui_bases.o $(OBJ)/mui_varargs.o

all: $(BUILD)/$(NAME).class $(BUILD)/RtwReload $(BUILD)/RtwLog $(BUILD)/RtwSettings $(BUILD)/RtwScan $(BUILD)/RtwJoin $(BUILD)/RtwReg $(BUILD)/RtwBench

$(BUILD)/RtwScan $(BUILD)/RtwJoin $(BUILD)/RtwReg $(BUILD)/RtwBench: $(BUILD)/%: tools/%.c
	mkdir -p $(dir $@)
	$(CC) -O2 -m68020-60 -noixemul -Wall -Wno-pointer-sign -Wno-int-conversion -D__amigaos3__ -Iinclude -o $@ $<

$(BUILD)/RtwReload $(BUILD)/RtwLog $(BUILD)/RtwSettings: $(BUILD)/%: tools/%.c
	mkdir -p $(dir $@)
	$(CC) -O2 -m68020-60 -noixemul -Wall -Wno-pointer-sign -Wno-int-conversion -D__amigaos3__ -D__USE_SYSBASE -DPOSEIDON_BASE_NAME=ps \
		-include $(POSEIDON_SDK)/support/os3/compat.h -I$(POSEIDON_SDK)/support/os3/include \
		-I$(POSEIDON_SDK)/build/sdk/include -o $@ $<

$(LIBDEFS): src/$(NAME).conf
	mkdir -p $(dir $@)
	$(PYTHON) $(POSEIDON_SDK)/tools/conf_to_libdefs.py $(NAME) class $< $@

$(OBJ)/%.o: src/%.c $(LIBDEFS)
	mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ)/class_startup.o: src/class_startup.c $(LIBDEFS)
	mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# the SDK's MUI glue, built with the SDK's own flags (no MUI SDK path)
GLUE_CFLAGS := -O2 -m68020-60 -mtune=68030 -noixemul -fshort-enums -MMD -MP \
	-Wno-int-conversion -Wno-implicit-function-declaration -Wno-incompatible-pointer-types \
	-D__amigaos3__ -D__USE_SYSBASE -DPOSEIDON_BASE_NAME=ps \
	-include $(POSEIDON_SDK)/support/os3/compat.h -I$(POSEIDON_SDK)/support/os3/include \
	-I$(POSEIDON_SDK)/build/sdk/include -idirafter $(MUI_SDK)/include -DNO_INLINE_STDARG

$(OBJ)/mui_bases.o $(OBJ)/mui_varargs.o: $(OBJ)/%.o: $(POSEIDON_SDK)/support/os3/%.c
	mkdir -p $(dir $@)
	$(CC) $(GLUE_CFLAGS) -c $< -o $@

$(OBJ)/gui.o: EXTRA_CFLAGS += -DMUIMASTER_YES_INLINE_STDARG -Wno-discarded-qualifiers

$(OBJ)/debug_stubs.o: $(POSEIDON_SDK)/support/os3/debug_stubs.c
	mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/$(NAME).class: $(OBJS)
	$(CC) -m68020-60 -noixemul -nostartfiles -o $@.unstripped $^ -lmui -lamiga
	$(STRIP) --strip-all -o $@ $@.unstripped
	@ls -l $@

clean:
	rm -rf $(BUILD)

.PHONY: all clean
-include $(OBJS:.o=.d)

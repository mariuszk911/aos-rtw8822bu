# rtw8822bu class - build inside amigadev/m68k-amigaos-gcc:with-make (see build.sh)
#   make [clean]                    every stack (build/<stack>/)
#   make STACK=poseidon|neptune [clean]  one stack
SHELL := /bin/sh
MAKEFLAGS += --no-builtin-rules
.SUFFIXES:
.DELETE_ON_ERROR:

STACKS := poseidon neptune

ifeq ($(STACK),)

all: $(STACKS)

$(STACKS):
	$(MAKE) STACK=$@

clean:
	rm -rf build

.PHONY: all clean $(STACKS)

else

POSEIDON_SDK ?= /sdk/poseidon
NEPTUNE_SDK  ?= /sdk/neptune
MUI_SDK      ?= /root/build/mui/SDK/MUI/C
CC     := m68k-amigaos-gcc
STRIP  := m68k-amigaos-strip
SFDC   := sfdc

BUILD := build/$(STACK)
OBJ   := $(BUILD)/obj

ifeq ($(STACK),poseidon)
CLASS       := rtw8822bu.class
STACK_FLAGS := -DPOSEIDON_BASE_NAME=ps \
	-include $(POSEIDON_SDK)/support/os3/compat.h \
	-I$(POSEIDON_SDK)/support/os3/include \
	-I$(POSEIDON_SDK)/build/sdk/include
STACK_HDRS  :=
else ifeq ($(STACK),neptune)
CLASS       := rtw8822bu.usbclass
SFD         := $(NEPTUNE_SDK)/neptune.library/neptune.sfd
SFD_GEN     := $(BUILD)/sfd
STACK_FLAGS := -DNEPTUNE_BASE_NAME=ps \
	-include src/neptune/compat.h \
	-I$(NEPTUNE_SDK)/include -I$(SFD_GEN)
STACK_HDRS  := $(SFD_GEN)/proto/neptune.h
else
$(error STACK must be one of: $(STACKS))
endif

# driver core, then the built-in WiFi manager (src/wifimanager)
SRCS := class class_startup dev hal_usb mac fw macinit phy channel h2c scan \
	rx tx station sec wpa crypto power dig tables_8822b efuse probe diag led \
	link settings \
	$(addprefix wifimanager/,gui wm_presenter wm_model wm_view_mui mui_glue)
OBJS := $(addprefix $(OBJ)/,$(addsuffix .o,$(SRCS)))

SHELL_TOOLS := RtwScan RtwJoin RtwReg RtwBench
STACK_TOOLS := RtwReload RtwLog RtwSettings
TOOLS := $(addprefix $(BUILD)/,$(SHELL_TOOLS) $(STACK_TOOLS))

TOOL_CFLAGS := -O2 -m68020-60 -noixemul -Wall -Wno-pointer-sign -Wno-int-conversion -D__amigaos3__ -Iinclude

RTW_DATE := $(shell date +%d.%m.%Y)

# recursive: the target-specific OBJ_CFLAGS below must reach it; EXTRA_CFLAGS is the user's
CFLAGS = -O2 -m68020-60 -mtune=68030 -noixemul -fshort-enums -MMD -MP \
	-Wall -Wno-pointer-sign -Wno-unused-function -Wno-int-conversion \
	-D__amigaos3__ -D__USE_SYSBASE $(STACK_FLAGS) \
	-Isrc/$(STACK) -Isrc -Iinclude \
	-idirafter $(MUI_SDK)/include \
	-DRTW_DATE=\"$(RTW_DATE)\" $(OBJ_CFLAGS) $(EXTRA_CFLAGS)

all: $(BUILD)/$(CLASS) $(TOOLS)

$(addprefix $(BUILD)/,$(SHELL_TOOLS)): $(BUILD)/%: tools/%.c
	mkdir -p $(dir $@)
	$(CC) $(TOOL_CFLAGS) -o $@ $<

$(addprefix $(BUILD)/,$(STACK_TOOLS)): $(BUILD)/%: tools/%.c src/$(STACK)/usbstack.h $(STACK_HDRS)
	mkdir -p $(dir $@)
	$(CC) $(TOOL_CFLAGS) -D__USE_SYSBASE $(STACK_FLAGS) -Isrc/$(STACK) -o $@ $<

# sfdc echoes every prototype on stderr, even with -q
ifeq ($(STACK),neptune)
$(SFD_GEN)/proto/neptune.h: $(SFD)
	mkdir -p $(SFD_GEN)/clib $(SFD_GEN)/inline $(SFD_GEN)/proto
	$(SFDC) -q --addvectors none --target m68k-amigaos --mode clib -o $(SFD_GEN)/clib/neptune_protos.h $< 2>/dev/null
	$(SFDC) -q --addvectors none --target m68k-amigaos --mode macros -o $(SFD_GEN)/inline/neptune.h $< 2>/dev/null
	$(SFDC) -q --addvectors none --target m68k-amigaos --mode proto -o $@ $< 2>/dev/null
endif

$(OBJ)/%.o: src/%.c $(STACK_HDRS)
	mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# the SDK's inline varargs MUI constructors are replaced by wifimanager/mui_glue.c
MUI_OBJS := $(addprefix $(OBJ)/wifimanager/,gui.o wm_view_mui.o mui_glue.o)
$(MUI_OBJS): OBJ_CFLAGS += -DNO_INLINE_STDARG
$(OBJ)/wifimanager/wm_view_mui.o: OBJ_CFLAGS += -Wno-discarded-qualifiers

$(BUILD)/$(CLASS): $(OBJS)
	$(CC) -m68020-60 -noixemul -nostartfiles -o $@.unstripped $^ -lmui -lamiga
	$(STRIP) --strip-all -o $@ $@.unstripped
	@ls -l $@

clean:
	rm -rf $(BUILD)

.PHONY: all clean
-include $(OBJS:.o=.d)

endif

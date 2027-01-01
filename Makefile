# Plain "make" builds everything, whatever rule comes first below.
.DEFAULT_GOAL := all


# NVIDIA's Linux glue (kernel-open/nvidia/*.c) against the linuxkpi: which
# files compile, and link against the kernel (tools/nvglue.sh).
nvidia-glue: kernel
	@test -n "$(NVSRC)" || { echo "make nvidia-glue NVSRC=<open-gpu-kernel-modules checkout>"; exit 1; }
	sh tools/nvglue.sh $(NVSRC) $(BUILD)/nvidia/glue $(CC) $(BUILD)/ditto.elf

# The linuxkpi defines no symbol outside lkpi_* (so none can clash with,
# or override a weak one of, Ditto's), and its headers stand alone.
check-linuxkpi: kernel
	@bad=$$($(NM) -g --defined-only $(LKPI_OBJ) | awk 'NF == 3 && $$3 !~ /^lkpi_/ { print $$3 }'); \
	    if [ -n "$$bad" ]; then echo "check-linuxkpi: symbols outside lkpi_*: $$bad"; exit 1; fi
	@for h in kernel/linux/include/linux/*.h kernel/linux/include/linux/*/*.h kernel/linux/include/asm/*.h kernel/linux/include/uapi/linux/*.h kernel/linux/include/sound/*.h kernel/linux/include/soc/*/*.h kernel/linux/include/acpi/*.h kernel/linux/include/trace/*.h; do \
	    printf '#include <%s>\n' "$${h#kernel/linux/include/}" | \
	    $(CC) $(LKPI_CFLAGS) -fsyntax-only -x c - || { echo "check-linuxkpi: $$h does not stand alone"; exit 1; }; \
	done
	@echo "check-linuxkpi: $(words $(LKPI_OBJ)) objects, symbols all lkpi_*, headers stand alone"
# Ditto build.
#
#   make            kernel (build/ditto.bin) and user programs
#   make run        boot Ditto in QEMU with the screen and serial console
#   make run-serial boot Ditto with the console in this terminal
#   make check-boot boot Ditto, type commands at it, power it off
#   make test       boot with /sbin/utest as PID 1 and run every user test
#                   (T=name runs just /test/name)
#
# SPDX-License-Identifier: MIT

BUILD   ?= build
# Outputs that check targets name as prerequisites before their own rules:
# defined here so the prerequisites are not empty.
DITTO_CPIO := $(BUILD)/ditto-initramfs.cpio
WINRUN     := $(BUILD)/user/w64/winrun
FSSTRESS   := $(BUILD)/host/fsstress
CC      := clang
LD      := ld.lld

# Newer compilers than the ones Ditto is tested with (clang 18, GCC 13)
# bring new warnings; with -Werror they would stop the build, so there
# the warnings stay warnings.  `make WERROR=-Werror` or `WERROR=` to choose.
CLANG_MAJOR := $(shell $(CC) -dumpversion 2>/dev/null | cut -d. -f1)
GCC_MAJOR   := $(shell gcc -dumpversion 2>/dev/null | cut -d. -f1)
WERROR ?= $(shell [ "$(CLANG_MAJOR)" -le 18 ] 2>/dev/null && [ "$(GCC_MAJOR)" -le 13 ] 2>/dev/null && echo -Werror)
# GCC 15 and later link libatomic by themselves unless told not to, and
# GCC 16 writes debug sections whose relocations Ditto's dld does not read.
cc-option = $(shell $(1) $(2) -c -x c /dev/null -o /dev/null >/dev/null 2>&1 && echo $(2))
OBJCOPY := llvm-objcopy
NM      := llvm-nm
QEMU    ?= qemu-system-x86_64

KERNEL_CFLAGS := --target=x86_64-unknown-elf -std=c11 -ffreestanding -nostdlib \
	-mno-red-zone -mno-mmx -mno-sse -mno-sse2 -mno-80387 -mcmodel=kernel \
	-fno-pic -fno-pie -fno-stack-protector -fno-omit-frame-pointer \
	-fno-asynchronous-unwind-tables -fno-common \
	-O2 -g -Wall -Wextra $(WERROR) -Wno-unused-parameter -Wstrict-prototypes \
	-Ikernel/include -MMD -MP
KERNEL_ASFLAGS := --target=x86_64-unknown-elf -Ikernel/include -MMD -MP -g

KERNEL_C := $(sort $(wildcard kernel/core/*.c kernel/mm/*.c kernel/drivers/*.c \
	kernel/lib/*.c kernel/test/*.c kernel/arch/x86_64/*.c kernel/fs/*.c kernel/fs/dittofs/*.c kernel/fs/ext4/*.c kernel/fs/fat/*.c kernel/fs/iso9660/*.c kernel/fs/exfat/*.c kernel/fs/ntfs/*.c kernel/fs/proc/*.c kernel/fs/fuse/*.c kernel/net/*.c kernel/proc/*.c kernel/rr/*.c kernel/sys/*.c))
KERNEL_S := $(sort $(wildcard kernel/arch/x86_64/*.S))
KERNEL_OBJ := $(KERNEL_S:%.S=$(BUILD)/%.o) $(KERNEL_C:%.c=$(BUILD)/%.o)

# The Linux kernel API layer, linuxkpi (kernel/linux, docs/nvidia.md).
# bridge.c is Ditto code; the rest, and its tests, see only the
# Linux-shaped headers in kernel/linux/include (GNU C, as Linux).
LKPI_C := $(sort $(filter-out kernel/linux/bridge.c,$(wildcard kernel/linux/*.c kernel/linux/test/*.c)))
LKPI_OBJ := $(LKPI_C:%.c=$(BUILD)/%.o)
# -nostdinc: only the compiler's own headers, never the build machine's
# Linux headers in /usr/include (they would pass for linuxkpi ones).
LKPI_CFLAGS := $(filter-out -Ikernel/include -std=c11,$(KERNEL_CFLAGS)) -std=gnu11 -Ikernel/linux/include \
	-nostdinc -isystem $(shell $(CC) -print-resource-dir)/include
KERNEL_OBJ += $(BUILD)/kernel/linux/bridge.o $(LKPI_OBJ)

.PHONY: update-bundle update-serve update-usb
.PHONY: nvidia-core nvidia-modeset-core nvidia-glue check-linuxkpi check-pci check-dinstall check-gameio vulkan-debs check-vulkan check-dxvk check-root check-pam check-sandbox bwrap-deb check-update check-install update-image update-disk check-settings check-fish fish-debs fuse-debs check-fuse appimage-files check-appimage dist winrun check-claude check-aur check-xwayland check-wayland bench-firefox check-virtio-gpu check-drm check-glsl check-pe check-3d check-quake check-q3 disk run-disk check-boot-disk check-boot-uefi efi check-net check-das check-dld check-hanlang all kernel user win image run run-serial check check-boot check-screen check-sound check-win check-fs check-disk check-ahci check-nvme check-usb check-diag check-crypto check-tls check-ext4 check-fat check-exfat check-ntfs check-iso check-linux check-apt host-tools test clean
all: kernel user

kernel: $(BUILD)/ditto.bin

# `make V=1` prints full command lines.
ifeq ($(V),1)
Q :=
msg = @true
else
Q := @
msg = @printf '  %-8s %s\n' $(1) $(2)
endif

# Build tools (tools/*.c): C programs for the build machine, in build/host.
# HOST_CC and HOST_CFLAGS are set with the other host programs below.
TOOL_NAMES := vkgen vkgen32 mkbmp gen_syscall_list gen_syscall_names gen_kallsyms w64exports mkfont mkcpio mkdisk mkupdate fat32test mkrootfs fh4conv mkiso fatcheck mkexfat exfatcheck mkntfs ntfsls mkimports glsltest mkcabundle fontsubset glheaders mksqfs glibcver mkbundle
TOOLS_DIR  := $(BUILD)/host
# for the test programs that run them
export DITTO_TOOLS := $(abspath $(TOOLS_DIR))
export DITTO_SRC   := $(CURDIR)
$(addprefix $(TOOLS_DIR)/,$(TOOL_NAMES)): $(TOOLS_DIR)/%: tools/%.c tools/tool.c tools/tool.h
	@mkdir -p $(dir $@)
	$(call msg,HOSTCC,$@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(filter %.c,$^) -o $@ -lm $(if $(filter glsltest,$(notdir $@)),-ldl)
$(TOOLS_DIR)/mkdisk $(TOOLS_DIR)/fat32test: tools/fat32.c tools/fat32.h boot/bootfmt.h
$(TOOLS_DIR)/mkupdate: user/tls/sha2.c user/tls/crypto.h boot/bootfmt.h
$(TOOLS_DIR)/mkbundle: user/tls/sha2.c user/tls/ed25519.c user/tls/crypto.h boot/bootfmt.h tools/fat32.c tools/fat32.h
$(TOOLS_DIR)/mkexfat $(TOOLS_DIR)/exfatcheck: tools/exfat.c tools/exfat.h
$(TOOLS_DIR)/mkntfs $(TOOLS_DIR)/ntfsls: tools/ntfs.c tools/ntfs.h
# The test programs (tools/*test.c) drive Ditto in QEMU through tools/vm.c.
# Those that read its screen use tools/screen.c too.
SCREEN_NAMES := vktest screentest wintest fishtest settingstest dinstalltest vgputest drmtest wltest firefoxtest g3dtest quaketest q3test winshot dwinbench appimagetest
TEST_NAMES := diagtest updserve gameiotest fusetest boottest pamtest updatetest installtest linuxtest roottest claudetest apttest aurtest xwltest nettest dfstest disktest nvmetest isotest ahcitest ext4test soundtest fattest dastest petest usbtest exfattest ntfstest $(SCREEN_NAMES) pe32test ffbench sbxtest
$(addprefix $(TOOLS_DIR)/,$(TEST_NAMES)): $(TOOLS_DIR)/%: tools/%.c tools/vm.c tools/vm.h tools/tool.c tools/tool.h
	@mkdir -p $(dir $@)
	$(call msg,HOSTCC,$@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(filter %.c,$^) -o $@ -lpthread -lm $(if $(filter $(SCREEN_NAMES),$(notdir $@)),-lz)
$(addprefix $(TOOLS_DIR)/,dfstest disktest nvmetest ahcitest usbtest): tools/dfs.c tools/dfs.h
$(addprefix $(TOOLS_DIR)/,nvmetest isotest ahcitest ext4test fattest usbtest): tools/disks.c tools/disks.h
$(addprefix $(TOOLS_DIR)/,$(SCREEN_NAMES)): tools/screen.c tools/screen.h
$(TOOLS_DIR)/exfattest: tools/exfat.c tools/exfat.h
$(TOOLS_DIR)/ntfstest: tools/ntfs.c tools/ntfs.h
$(TOOLS_DIR)/installtest: tools/fat32.c tools/fat32.h user/sbin/gpt.h

$(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	$(call msg,CC,$<)
	$(Q)$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(LKPI_OBJ): $(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	$(call msg,CC,$<)
	$(Q)$(CC) $(LKPI_CFLAGS) -c $< -o $@

$(BUILD)/%.o: %.S
	@mkdir -p $(dir $@)
	$(call msg,AS,$<)
	$(Q)$(CC) $(KERNEL_ASFLAGS) -c $< -o $@

# The system-call table lists every sys_* handler; regenerate it when any
# kernel source changes (the file is only rewritten if its contents change).
kernel/sys/syscall_list.inc: $(filter-out kernel/sys/syscall.c,$(KERNEL_C)) tools/syscall_names.txt $(TOOLS_DIR)/gen_syscall_list
	$(Q)$(TOOLS_DIR)/gen_syscall_list tools/syscall_names.txt $@ $(KERNEL_C)
$(BUILD)/kernel/sys/syscall.o: kernel/sys/syscall_list.inc

KLD := $(LD) -nostdlib -z max-page-size=4096 -T kernel/arch/x86_64/kernel.ld

# Two-pass link: pass 1 with an empty symbol table, then the real table.
# The table section comes after all code, so pass 1 addresses are final.
$(BUILD)/ditto.elf: $(KERNEL_OBJ) kernel/arch/x86_64/kernel.ld $(TOOLS_DIR)/gen_kallsyms
	$(call msg,LD,$@)
	$(Q)$(TOOLS_DIR)/gen_kallsyms > $(BUILD)/kallsyms0.S
	$(Q)$(CC) $(KERNEL_ASFLAGS) -c $(BUILD)/kallsyms0.S -o $(BUILD)/kallsyms0.o
	$(Q)$(KLD) -o $(BUILD)/ditto.pass1.elf $(KERNEL_OBJ) $(BUILD)/kallsyms0.o
	$(Q)$(NM) -n $(BUILD)/ditto.pass1.elf > $(BUILD)/ditto.pass1.nm
	$(Q)$(TOOLS_DIR)/gen_kallsyms $(BUILD)/ditto.pass1.nm > $(BUILD)/kallsyms.S
	$(Q)$(CC) $(KERNEL_ASFLAGS) -c $(BUILD)/kallsyms.S -o $(BUILD)/kallsyms.o
	$(Q)$(KLD) -o $@ $(KERNEL_OBJ) $(BUILD)/kallsyms.o
	$(Q)$(NM) -n $@ | grep -i ' t ' > $(BUILD)/ditto.nm.check; \
	    grep -i ' t ' $(BUILD)/ditto.pass1.nm | cmp -s - $(BUILD)/ditto.nm.check \
	    || { echo "kallsyms: function addresses moved between passes" >&2; rm -f $@; exit 1; }

$(BUILD)/ditto.bin: $(BUILD)/ditto.elf
	$(call msg,OBJCOPY,$@)
	$(Q)$(OBJCOPY) -O binary $< $@

# ---- user programs: static Linux binaries built against musl ----
USER_CC     ?= musl-gcc
USER_DEBUG  := $(shell [ "$(GCC_MAJOR)" -ge 16 ] 2>/dev/null && echo -g0 || echo -g)
USER_CFLAGS := -static -std=gnu11 -D_GNU_SOURCE -O2 $(USER_DEBUG) -Wall -Wextra $(WERROR) -Wno-unused-parameter \
	-Wno-sign-compare -Iuser/lib -Ikernel/include/uapi $(call cc-option,$(USER_CC),-fno-link-libatomic)
USER_TESTS  := $(patsubst user/tests/%.c,$(BUILD)/user/test/%,$(sort $(wildcard user/tests/*.c)))
# i386 test programs (user/tests32): freestanding, built by clang for i386.
USER_TESTS32 := $(patsubst user/tests32/%.c,$(BUILD)/user/test/%,$(sort $(wildcard user/tests32/*.c)))
USER_TESTS  += $(USER_TESTS32)
USER_SBIN   := $(patsubst user/sbin/%.c,$(BUILD)/user/sbin/%,$(sort $(wildcard user/sbin/*.c)))
USER_LIB_H  := $(wildcard user/lib/*.h)
# Code shared by dsh and ditto-cmd (echo, printf, test).
USER_LIB_OBJS := $(patsubst user/lib/%.c,$(BUILD)/user/lib/%.o,$(sort $(wildcard user/lib/*.c)))

# TLS (user/tls): the cryptography, X.509 and the TLS 1.3/1.2 client, for
# fetch and tls in ditto-cmd.
TLS_SRCS := $(sort $(wildcard user/tls/*.c))
TLS_H    := $(wildcard user/tls/*.h)
TLS_OBJS := $(patsubst user/tls/%.c,$(BUILD)/user/tls/%.o,$(TLS_SRCS))
# The roots Ditto trusts: Mozilla's list (certs/README.md).
CA_BUNDLE := certs/ca-certificates.crt

# dsh, the Ditto shell (user/sh): /bin/dsh in the test image, /bin/sh in Ditto.
DSH_SRCS := $(sort $(wildcard user/sh/*.c))
DSH_OBJS := $(patsubst user/sh/%.c,$(BUILD)/user/sh/%.o,$(DSH_SRCS))
DSH      := $(BUILD)/user/bin/dsh

# ditto-cmd (user/cmd): Ditto's own commands in one program, with a link
# per command.  The names come from the command tables.
DCMD_SRCS  := $(sort $(wildcard user/cmd/*.c))
DCMD_OBJS  := $(patsubst user/cmd/%.c,$(BUILD)/user/cmd/%.o,$(DCMD_SRCS))
DCMD       := $(BUILD)/user/bin/ditto-cmd
DCMD_NAMES := $(shell sed -n 's/^    { "\([a-z0-9[-]*\)", [a-z_]*_main,.*/\1/p' $(DCMD_SRCS))

# ditto-rr (user/rr): record, replay and rewind any program.
DRR_SRCS := $(sort $(wildcard user/rr/*.c))
DRR_OBJS := $(patsubst user/rr/%.c,$(BUILD)/user/rr/%.o,$(DRR_SRCS))
DRR      := $(BUILD)/user/bin/ditto-rr

# das (user/tc): the Ditto assembler, for Ditto and for the build machine.
DAS      := $(BUILD)/user/bin/das
DAS_HOST := $(BUILD)/host/das

$(DAS): user/tc/das.c
	@mkdir -p $(dir $@)
	$(call msg,UCC,$<)
	$(Q)$(USER_CC) $(USER_CFLAGS) $< -o $@

$(DAS_HOST): user/tc/das.c
	@mkdir -p $(dir $@)
	$(call msg,HOSTCC,$@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $< -o $@

# dld (user/tc): the Ditto linker, for Ditto and for the build machine.
DLD      := $(BUILD)/user/bin/dld
DLD_HOST := $(BUILD)/host/dld
DLD_BIN  := $(BUILD)/host/dldbin

$(DLD): user/tc/dld.c
	@mkdir -p $(dir $@)
	$(call msg,UCC,$<)
	$(Q)$(USER_CC) $(USER_CFLAGS) $< -o $@

$(DLD_HOST): user/tc/dld.c
	@mkdir -p $(dir $@)
	$(call msg,HOSTCC,$@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $< -o $@

# ditto-link (user/tc): das + dld + musl, in gcc's place for .s files.
DLINK      := $(BUILD)/user/bin/ditto-link
DLINK_HOST := $(BUILD)/host/ditto-link

$(DLINK): user/tc/link.c
	@mkdir -p $(dir $@)
	$(call msg,UCC,$<)
	$(Q)$(USER_CC) $(USER_CFLAGS) $< -o $@

$(DLINK_HOST): user/tc/link.c
	@mkdir -p $(dir $@)
	$(call msg,HOSTCC,$@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $< -o $@

# hanlang (github.com/sejunch/hanlang), Ditto's scripting language.  Its
# compiler is built from source by ports/hanlang/build.sh with das, dld
# and musl, and goes into both images with its runtime and library.
# HANLANG names the source; without it Ditto is built without hanlang.
HANLANG ?= $(firstword $(wildcard ../ext/hanlang ../hanlang))
HAN := $(BUILD)/user/bin/han

$(HAN): user/tc/han.c
	@mkdir -p $(dir $@)
	$(call msg,UCC,$<)
	$(Q)$(USER_CC) $(USER_CFLAGS) $< -o $@

ifneq ($(HANLANG),)
HANC_OUT := $(BUILD)/hanlang
HANC     := $(HANC_OUT)/bin/hanc
HANLANG_DEPS := $(wildcard $(HANLANG)/bootstrap/* $(HANLANG)/compiler/* $(HANLANG)/runtime/* $(HANLANG)/lib/*) \
	$(wildcard ports/hanlang/*)

$(HANC): $(HANLANG_DEPS) $(DAS_HOST) $(DLD_HOST) $(DLINK_HOST)
	$(call msg,HANLANG,$(HANLANG))
	$(Q)sh ports/hanlang/build.sh $(HANLANG) $(HANC_OUT) $(BUILD)/host >/dev/null

# hanlang's own test suite on this machine, with das, dld and musl.
check-hanlang: $(HANC) $(DLINK_HOST)
	@sh ports/hanlang/check.sh $(HANC_OUT) $(BUILD)/host

# The language tests run in Ditto: hanlang's own example programs and
# tests, with the output its test suite expects (tests/expected/), and
# the compiler's own source (as patched for Ditto), which it rebuilds.
HAN_TESTS := $(addprefix $(HANLANG)/,examples/demo.han examples/demo2.han examples/demo3.han \
	tests/t_list.han tests/t_str.han tests/t_struct.han tests/t_dict.han tests/t_tree.han \
	tests/t_lib.han tests/t_sortlib.han tests/t_thread2.han tests/t_relib.han tests/t_file.han \
	tests/t_float.han tests/t_args.han tests/t_div0.han tests/t_try.han tests/t_gc.han \
	tests/t_gpu.han tests/t_gpu2.han tests/t_gpu3.han)
HAN_TESTS := $(wildcard $(HAN_TESTS))
# hanlang's GPU ray tracer, compiled ahead (it runs on the CPU in Ditto: ports/hanlang/gpu-cpu.c)
# for the launcher, and hanlang's examples in /usr/share/hanlang/examples.
HANRAY    := $(BUILD)/user/bin/hanray
$(HANRAY): $(HANC) $(DLINK_HOST)
	@mkdir -p $(dir $@)
	$(call msg,HANC,$@)
	$(Q)HANC_LINK=$(abspath $(DLINK_HOST)) DITTO_LIBC=$(MUSL_LIB) $(HANC_OUT)/work/hanc \
	    $(HANLANG)/examples/GPU/광선추적.han -o $@
HAN_FILES := $(HANC) $(HAN) $(HANRAY)
HAN_CPIO  := bin/hanc=$(HANC) bin/han=$(HAN) bin/hanray=$(HANRAY) lib/ lib/hanlang/=$(HANC_OUT)/lib/hanlang/ \
	usr/share/hanlang/ usr/share/hanlang/examples/=$(HANLANG)/examples/ \
	usr/share/hanlang/examples/GPU/=$(HANLANG)/examples/GPU/ \
	usr/share/hanlang/examples/게임/=$(HANLANG)/examples/게임/
HAN_TEST_CPIO := test/hanc/ test/hanc/한랭.han=$(HANC_OUT)/work/compiler/한랭.han test/han/ \
	$(foreach t,$(HAN_TESTS),test/han/$(notdir $(t))=$(t) \
	    test/han/$(basename $(notdir $(t))).out=$(HANLANG)/tests/expected/$(subst /,_,$(patsubst $(HANLANG)/%,%,$(dir $(t))))$(basename $(notdir $(t))).out)
endif

# gcc -B$(DLD_BIN)/ links with dld instead of GNU ld.
$(DLD_BIN)/ld: $(DLD_HOST)
	@mkdir -p $(dir $@)
	$(Q)ln -sf ../dld $@

# User programs are linked with dld; make USER_LD=gnu links them with GNU ld.
USER_LD ?= dld
ifeq ($(USER_LD),dld)
USER_CFLAGS += -B$(abspath $(DLD_BIN))/
USER_PROGRAMS_LINK_DEP := $(DLD_BIN)/ld
endif

# For the toolchain test in Ditto: the dld test programs as assembly, next
# to what they print when built and run on this machine.
TC_TESTS_SRC := $(sort $(wildcard user/tc/tests/dld/*.c))
TC_TESTS     := $(patsubst user/tc/tests/dld/%.c,$(BUILD)/tc-tests/%.s,$(TC_TESTS_SRC)) \
	$(patsubst user/tc/tests/dld/%.c,$(BUILD)/tc-tests/%.expected,$(TC_TESTS_SRC))
TC_TEST_CFLAGS := -static -std=gnu11 -D_GNU_SOURCE -pthread -O2 -fno-asynchronous-unwind-tables

$(BUILD)/tc-tests/%.s: user/tc/tests/dld/%.c
	@mkdir -p $(dir $@)
	$(call msg,UCC,$@)
	$(Q)$(USER_CC) $(TC_TEST_CFLAGS) -S $< -o $@

$(BUILD)/tc-tests/%.expected: user/tc/tests/dld/%.c
	@mkdir -p $(dir $@)
	$(call msg,RUN,$@)
	$(Q)musl-gcc $(TC_TEST_CFLAGS) $< -o $(BUILD)/tc-tests/$*.host -lm
	$(Q)(cd $(BUILD)/tc-tests && ./$*.host > $*.expected 2>&1; echo "exit $$?" >> $*.expected)

# musl's start files and C library, for linking inside Ditto.
MUSL_LIB  := $(or $(patsubst %/libc.a,%,$(firstword $(wildcard /usr/lib/x86_64-linux-musl/libc.a /usr/lib/musl/lib/libc.a))),/usr/lib/x86_64-linux-musl)
MUSL_CPIO := usr/ usr/lib/ usr/lib/musl/ $(foreach f,crt1.o crti.o crtn.o libc.a,usr/lib/musl/$(f)=$(MUSL_LIB)/$(f))

# gl.c's GLSL compiler against Mesa: the same programs drawn by both, every
# pixel compared (tools/glsltest.c).  Needs Xvfb and Mesa on the host.
GLSL_HOST := $(BUILD)/host/glslrun
GLSL_SRCS := $(addprefix user/w64/glsl_,pp.c parse.c gen.c link.c exec.c)
$(GLSL_HOST): $(GLSL_SRCS) user/w64/test/glsl/glslrun.c $(wildcard user/w64/glsl*.h)
	@mkdir -p $(dir $@)
	$(Q)$(HOST_CC) -std=gnu11 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Wno-unused-parameter \
		-Wno-sign-compare -Iuser/w64 -Iuser/win -o $@ user/w64/test/glsl/glslrun.c $(GLSL_SRCS) -lm
check-glsl: $(GLSL_HOST) $(TOOLS_DIR)/glsltest
	@if command -v xvfb-run >/dev/null; then LIBGL_ALWAYS_SOFTWARE=1 ASAN_OPTIONS=detect_leaks=0 \
		xvfb-run -a $(TOOLS_DIR)/glsltest $(GLSL_HOST); else echo "check-glsl: skipped (needs xvfb-run)"; fi

# dld against GNU ld: link C programs both ways and compare what they do.
check-dld: $(DLD_HOST)
	@sh tools/dldtest.sh $(DLD_HOST)

# das against GNU as, byte for byte: hand-written cases, then gcc's output
# for every C file of Ditto at three optimisation levels (tools/dastest.c).
check-das: $(DAS_HOST) $(TOOLS_DIR)/dastest
	@$(TOOLS_DIR)/dastest $(DAS_HOST) --cflags "-fno-asynchronous-unwind-tables -ffreestanding \
	    -Ikernel/include -Iuser/lib -Ikernel/include/uapi" user/tc/tests/*.s \
	    $(sort $(wildcard kernel/*/*.c kernel/*/*/*.c user/*/*.c user/tc/tests/dld/*.c))

user: $(USER_TESTS) $(USER_SBIN) $(DFS_SBIN) $(DSH) $(DCMD) $(DRR) $(DAS) $(DLD) $(DLINK) $(HAN_FILES) $(WIN_BINS)

$(USER_TESTS) $(USER_SBIN) $(DFS_SBIN) $(DSH) $(DCMD) $(DRR) $(DAS) $(DLD) $(DLINK) $(HAN): | $(USER_PROGRAMS_LINK_DEP)

# The graphical window system (user/win): the display server dwin and its
# programs.  The terminal reuses the console's emulator and the Hangul
# input method from the kernel's sources, compiled again for user space.
WIN_PROGS  := dwin dterm dclock dmon dpaint dxview dedit dfiles dsettings dinstall dwbench dwl wltest wlbench kmstest dwabuse
WIN_BINS   := $(addprefix $(BUILD)/user/win/,$(WIN_PROGS))
WIN_H      := $(wildcard user/win/*.h) $(USER_LIB_H) $(wildcard user/settings/*.h)
WIN_KSRC   := kernel/core/term.c kernel/lib/utf8.c kernel/lib/hangul.c
WIN_KOBJS  := $(patsubst %.c,$(BUILD)/user/win/k/%.o,$(notdir $(WIN_KSRC)))
WIN_CFLAGS := $(USER_CFLAGS) -Ikernel/include
WIN_CPIO   := $(foreach p,$(WIN_PROGS),bin/$(p)=$(BUILD)/user/win/$(p))
SET_H      := $(wildcard user/settings/*.h)
SET_OBJS   := $(addprefix $(BUILD)/user/settings/,conf.o store.o registry.o users.o)
SETTINGS   := $(BUILD)/user/settings/settings
SETTINGS_BIN := $(BUILD)/user/settings/settings-bin

$(BUILD)/user/win/%.o: user/win/%.c $(WIN_H)
	@mkdir -p $(dir $@)
	$(call msg,UCC,$<)
	$(Q)$(USER_CC) $(WIN_CFLAGS) -c $< -o $@

$(BUILD)/user/win/k/%.o: kernel/core/%.c
	@mkdir -p $(dir $@)
	$(call msg,UCC,$<)
	$(Q)$(USER_CC) $(WIN_CFLAGS) -c $< -o $@

$(BUILD)/user/win/k/%.o: kernel/lib/%.c
	@mkdir -p $(dir $@)
	$(call msg,UCC,$<)
	$(Q)$(USER_CC) $(WIN_CFLAGS) -c $< -o $@

$(BUILD)/user/win/dwin: $(BUILD)/user/win/server.o $(BUILD)/user/win/gfx.o $(BUILD)/user/win/image.o $(BUILD)/user/win/k/hangul.o $(SET_OBJS)
$(BUILD)/user/win/dterm: $(BUILD)/user/win/dterm.o $(BUILD)/user/win/dwin.o $(BUILD)/user/win/gfx.o \
	$(BUILD)/user/win/k/term.o $(BUILD)/user/win/k/utf8.o $(SET_OBJS)
$(BUILD)/user/win/dclock: $(BUILD)/user/win/dclock.o $(BUILD)/user/win/dwin.o $(BUILD)/user/win/gfx.o
$(BUILD)/user/win/dwl: $(BUILD)/user/win/dwl.o $(BUILD)/user/win/xwm.o $(BUILD)/user/win/dwin.o $(BUILD)/user/win/gfx.o
$(BUILD)/user/win/wltest: $(BUILD)/user/win/wltest.o
$(BUILD)/user/win/dwabuse: $(BUILD)/user/win/dwabuse.o
$(BUILD)/user/win/wlbench: $(BUILD)/user/win/wlbench.o
$(BUILD)/user/win/kmstest: $(BUILD)/user/win/kmstest.o
$(BUILD)/user/win/dwbench: $(BUILD)/user/win/dwbench.o $(BUILD)/user/win/dwin.o $(BUILD)/user/win/gfx.o
$(BUILD)/user/win/dmon: $(BUILD)/user/win/dmon.o $(BUILD)/user/win/dwin.o $(BUILD)/user/win/gfx.o
$(BUILD)/user/win/dpaint: $(BUILD)/user/win/dpaint.o $(BUILD)/user/win/dwin.o $(BUILD)/user/win/gfx.o
$(BUILD)/user/win/dxview: $(BUILD)/user/win/dxview.o $(BUILD)/user/win/dwin.o $(BUILD)/user/win/gfx.o
$(BUILD)/user/win/dedit: $(BUILD)/user/win/dedit.o $(BUILD)/user/win/textbuf.o $(BUILD)/user/win/ui.o \
	$(BUILD)/user/win/dwin.o $(BUILD)/user/win/gfx.o $(SET_OBJS)
$(BUILD)/user/win/dfiles: $(BUILD)/user/win/dfiles.o $(BUILD)/user/win/fileops.o $(BUILD)/user/win/ui.o \
	$(BUILD)/user/win/dwin.o $(BUILD)/user/win/gfx.o $(SET_OBJS)

# Settings (user/settings): the table of every setting and the code that
# applies them, shared by the `settings` command, the Settings app
# (dsettings) and the programs that follow settings (dwin, dterm, dfiles).
$(BUILD)/user/settings/%.o: user/settings/%.c $(SET_H)
	@mkdir -p $(dir $@)
	$(call msg,UCC,$<)
	$(Q)$(USER_CC) $(USER_CFLAGS) -c $< -o $@
$(BUILD)/user/settings/cli.o: $(DITTO_RELEASE)
$(SETTINGS_BIN): $(BUILD)/user/settings/cli.o $(SET_OBJS)
# Installed setuid root: it lets administrators (wheel) change the
# machine's settings without being root, asking their password (cli.c).
$(SETTINGS): $(SETTINGS_BIN)
	$(call msg,SUID,$@)
	$(Q)cp $< $@ && chmod 4755 $@
$(DITTO_CPIO) $(BUILD)/test-initramfs.cpio: $(SETTINGS) $(DITTO_BUILD) $(UPDATE_PUB)
$(BUILD)/user/settings/login: $(BUILD)/user/settings/login.o $(SET_OBJS)
$(BUILD)/user/win/dsettings: $(BUILD)/user/win/dsettings.o $(BUILD)/user/win/ui.o $(BUILD)/user/win/image.o \
	$(BUILD)/user/win/dwin.o $(BUILD)/user/win/gfx.o $(SET_OBJS)
# The installer app: ditto install through settings install (user/win/dinstall.c).
$(BUILD)/user/win/dinstall: $(BUILD)/user/win/dinstall.o $(BUILD)/user/win/ui.o $(BUILD)/user/win/image.o \
	$(BUILD)/user/win/dwin.o $(BUILD)/user/win/gfx.o $(SET_OBJS)
# The time zones Settings offers, from the build machine's tz database.
ZONES := Asia/Seoul Asia/Pyongyang Asia/Tokyo Asia/Shanghai Asia/Hong_Kong Asia/Taipei Asia/Manila \
	Asia/Ho_Chi_Minh Asia/Bangkok Asia/Jakarta Asia/Singapore Asia/Kolkata Asia/Dubai Asia/Vladivostok \
	Australia/Sydney Pacific/Auckland Pacific/Honolulu America/Anchorage America/Los_Angeles \
	America/Denver America/Chicago America/New_York America/Toronto America/Mexico_City \
	America/Sao_Paulo Europe/London Europe/Paris Europe/Berlin Europe/Madrid Europe/Rome \
	Europe/Istanbul Europe/Moscow Africa/Cairo Africa/Johannesburg UTC
ZONEINFO_HOST ?= /usr/share/zoneinfo
ZONE_FILES := $(wildcard $(addprefix $(ZONEINFO_HOST)/,$(ZONES)))
ZONE_DIRS := usr/share/zoneinfo/ $(sort $(foreach z,$(ZONES),$(if $(findstring /,$(z)),usr/share/zoneinfo/$(firstword $(subst /, ,$(z)))/)))
# Which Ditto this is (Settings > 시스템 정보): the commit, written again
# only when it changes so the image is not built again for nothing.
DITTO_RELEASE := $(BUILD)/ditto-release
DITTO_RELEASE_TEXT := $(shell git -c safe.directory='*' log -1 --format='커밋 %h (%cd)' --date=short 2>/dev/null)
$(shell mkdir -p $(BUILD); [ "$$(cat $(DITTO_RELEASE) 2>/dev/null)" = "$(DITTO_RELEASE_TEXT)" ] || \
	echo "$(DITTO_RELEASE_TEXT)" > $(DITTO_RELEASE))
# The same for ditto update (user/sbin/ditto.c): the whole commit (with
# -dirty when the tree had changes) and its time, as lib/ditto/build.
DITTO_BUILD := $(BUILD)/ditto-build
DITTO_BUILD_TEXT := $(shell c=$$(git -c safe.directory='*' log -1 --format=%H 2>/dev/null); t=$$(git -c safe.directory='*' log -1 --format=%ct 2>/dev/null); \
	[ -n "$$(git -c safe.directory='*' status --porcelain --untracked-files=no 2>/dev/null)" ] && c="$$c-dirty"; echo "commit=$${c:-unknown} time=$${t:-0}")
$(shell [ "$$(cat $(DITTO_BUILD) 2>/dev/null | tr '\n' ' ' | sed 's/ $$//')" = "$(DITTO_BUILD_TEXT)" ] || \
	printf '%s\n' $(DITTO_BUILD_TEXT) > $(DITTO_BUILD))

# The key update bundles are signed with (tools/mkbundle.c): made at the
# first build, kept in build/update-key (make clean leaves it; never in
# git), its public half in the image as lib/ditto/update-key.pub.
UPDATE_KEY_DIR := $(BUILD)/update-key
UPDATE_KEY     := $(UPDATE_KEY_DIR)/ed25519.key
UPDATE_PUB     := $(UPDATE_KEY_DIR)/ed25519.pub
$(UPDATE_PUB): | $(TOOLS_DIR)/mkbundle
	@mkdir -p $(UPDATE_KEY_DIR) && chmod 700 $(UPDATE_KEY_DIR)
	$(Q)$(TOOLS_DIR)/mkbundle --genkey $(UPDATE_KEY) $@

SETTINGS_CPIO := bin/settings=$(SETTINGS) bin/login=$(BUILD)/user/settings/login etc/ditto-release=$(DITTO_RELEASE) lib/ditto/build=$(DITTO_BUILD) lib/ditto/update-key.pub=$(UPDATE_PUB) $(ZONE_DIRS) \
	$(foreach f,$(ZONE_FILES),usr/share/zoneinfo/$(patsubst $(ZONEINFO_HOST)/%,%,$(f))=$(f))

# 3D drawn by the CPU (user/3d): the renderer r3d, its test, and the game
# dcave ("빛 동굴"), which opens a window of the window system.
G3D_H      := $(wildcard user/3d/*.h)
G3D_BINS   := $(BUILD)/user/3d/dcave $(BUILD)/user/3d/r3dtest

$(BUILD)/user/3d/%.o: user/3d/%.c $(G3D_H) $(WIN_H)
	@mkdir -p $(dir $@)
	$(call msg,UCC,$<)
	$(Q)$(USER_CC) $(WIN_CFLAGS) -Iuser/win -c $< -o $@

$(BUILD)/user/3d/dcave: $(addprefix $(BUILD)/user/3d/,dcave.o game.o cave.o art.o r3d.o) \
	$(BUILD)/user/win/dwin.o $(BUILD)/user/win/gfx.o
$(BUILD)/user/3d/r3dtest: $(BUILD)/user/3d/r3dtest.o $(BUILD)/user/3d/r3d.o

WIN_BINS   += $(G3D_BINS)
WIN_BINS   += $(SETTINGS_BIN) $(BUILD)/user/settings/login
WIN_CPIO   += $(SETTINGS_CPIO)
WIN_CPIO   += bin/dcave=$(BUILD)/user/3d/dcave bin/r3dtest=$(BUILD)/user/3d/r3dtest

# The same game built as a Windows program (dcave.exe, see PE_DCAVE
# below), on Ditto as /bin/dcave.exe, when this machine has clang,
# lld-link and llvm-dlltool to build Windows programs.
PE_CC      ?= clang
PE_LINK    ?= lld-link
PE_DLLTOOL ?= llvm-dlltool
HAVE_PE    := $(and $(shell command -v $(PE_CC)),$(shell command -v $(PE_LINK)),$(shell command -v $(PE_DLLTOOL)))
ifneq ($(HAVE_PE),)
IMAGE_EXES := $(BUILD)/pe/dcave.exe $(BUILD)/pe/dcave_gl.exe $(BUILD)/pe/glcheck.exe $(BUILD)/pe/wavecheck.exe \
	      $(BUILD)/pe/gamesnd.exe $(BUILD)/pe/pe32/gamesnd32.exe $(BUILD)/pe/padcheck.exe $(BUILD)/pe/pe32/padcheck32.exe \
	      $(BUILD)/pe/kbcheck.exe $(BUILD)/pe/pe32/kbcheck32.exe $(BUILD)/pe/pe32/dcave_gl32.exe $(BUILD)/pe/pe32/glcheck32.exe
WIN_CPIO   += bin/dcave.exe=$(BUILD)/pe/dcave.exe bin/dcave_gl.exe=$(BUILD)/pe/dcave_gl.exe \
	      bin/glcheck.exe=$(BUILD)/pe/glcheck.exe bin/wavecheck.exe=$(BUILD)/pe/wavecheck.exe \
	      bin/gamesnd.exe=$(BUILD)/pe/gamesnd.exe bin/gamesnd32.exe=$(BUILD)/pe/pe32/gamesnd32.exe \
	      bin/padcheck.exe=$(BUILD)/pe/padcheck.exe bin/padcheck32.exe=$(BUILD)/pe/pe32/padcheck32.exe \
	      bin/kbcheck.exe=$(BUILD)/pe/kbcheck.exe bin/kbcheck32.exe=$(BUILD)/pe/pe32/kbcheck32.exe \
	      bin/dcave_gl32.exe=$(BUILD)/pe/pe32/dcave_gl32.exe bin/glcheck32.exe=$(BUILD)/pe/pe32/glcheck32.exe
endif

$(WIN_BINS): | $(USER_PROGRAMS_LINK_DEP)
	@mkdir -p $(dir $@)
	$(call msg,ULD,$@)
	$(Q)$(USER_CC) $(USER_CFLAGS) $^ -o $@

win: $(WIN_BINS)

# The renderer's checks, and the game drawn on Ditto against the same
# program on this machine (picture hashes), recorded and replayed, and
# played in a window with the keyboard.  See tools/g3dtest.c.
check-3d: kernel $(DITTO_CPIO) $(TOOLS_DIR)/g3dtest
	@timeout 1500 $(TOOLS_DIR)/g3dtest $(BUILD)/ditto.bin $(DITTO_CPIO) $(BUILD)/user/3d/r3dtest $(BUILD)/user/3d/dcave \
	    $(if $(HAVE_PE),$(BUILD)/pe/dcave.exe $(WINRUN) $(BUILD)/pe/dcave_gl.exe $(BUILD)/pe/pe32/dcave_gl32.exe)

# GLQuake (id Software's GPL source with ports/quake's patch) built as a
# Windows .exe and played on winrun and on Ditto: demos to the end on this
# machine and in Ditto, and its window on Ditto's screen.  The game data
# is not in the tree: QUAKE_GAME=DIR names a directory with id1/ in it
# (ports/quake/data.sh builds LibreQuake's).  See ports/quake/README.md.
QUAKE_OUT ?= $(BUILD)/quake
check-quake: kernel $(DITTO_CPIO) $(WINRUN) $(TOOLS_DIR)/quaketest $(TOOLS_DIR)/mkimports
	@if [ -z "$(QUAKE_GAME)" ]; then echo "check-quake: skipped (set QUAKE_GAME=DIR with id1/ in it, see ports/quake/README.md)"; \
	elif ! command -v $(PE_CC) >/dev/null || ! command -v $(PE_LINK) >/dev/null || ! command -v $(PE_DLLTOOL) >/dev/null; then \
	    echo "check-quake: skipped (needs clang, lld-link and llvm-dlltool)"; \
	else \
	    { [ $(QUAKE_OUT)/glquake.exe -nt ports/quake/glquake-ditto.patch ] || sh ports/quake/build.sh $(QUAKE_OUT); } && \
	    timeout 3600 $(TOOLS_DIR)/quaketest $(BUILD)/ditto.bin $(DITTO_CPIO) $(WINRUN) \
	        $(QUAKE_OUT)/glquake.exe $(QUAKE_GAME) $(if $(QUAKE_ALL_MAPS),--all-maps); \
	fi

# Quake III Arena's engine (ioquake3) and the OpenArena game, built as a
# Windows .exe and three DLLs by ports/ioq3/build.sh and played on winrun
# and on Ditto: a game with bots recorded and played back as a timedemo on
# this machine, the same demo in Ditto, and the window on Ditto's screen.
# The data is not in the tree: Q3_GAME=DIR names a directory with baseoa/
# in it (ports/ioq3/data.sh fetches OpenArena's).  See ports/ioq3/README.md.
Q3_OUT ?= $(BUILD)/ioq3
check-q3: kernel $(DITTO_CPIO) $(WINRUN) $(TOOLS_DIR)/q3test $(TOOLS_DIR)/mkimports
	@if [ -z "$(Q3_GAME)" ]; then echo "check-q3: skipped (set Q3_GAME=DIR with baseoa/ in it, see ports/ioq3/README.md)"; \
	elif ! command -v $(PE_CC) >/dev/null || ! command -v $(PE_LINK) >/dev/null || ! command -v $(PE_DLLTOOL) >/dev/null; then \
	    echo "check-q3: skipped (needs clang, lld-link and llvm-dlltool)"; \
	else \
	    { [ $(Q3_OUT)/ioquake3.exe -nt ports/ioq3/sdl_ditto.c ] || sh ports/ioq3/build.sh $(Q3_OUT); } && \
	    timeout 7200 $(TOOLS_DIR)/q3test $(BUILD)/ditto.bin $(DITTO_CPIO) $(WINRUN) $(Q3_OUT) $(Q3_GAME); \
	fi

$(BUILD)/user/rr/%.o: user/rr/%.c $(wildcard user/rr/*.h) kernel/include/uapi/ditto/rr.h kernel/sys/syscall_names.inc
	@mkdir -p $(dir $@)
	$(call msg,UCC,$<)
	$(Q)$(USER_CC) $(USER_CFLAGS) -Ikernel/include/uapi -c $< -o $@

$(DRR): $(DRR_OBJS) $(SET_OBJS)
	@mkdir -p $(dir $@)
	$(call msg,ULD,$@)
	$(Q)$(USER_CC) $(USER_CFLAGS) $^ -o $@

$(BUILD)/user/cmd/%.o: user/cmd/%.c user/cmd/cmd.h $(USER_LIB_H)
	@mkdir -p $(dir $@)
	$(call msg,UCC,$<)
	$(Q)$(USER_CC) $(USER_CFLAGS) -c $< -o $@

$(BUILD)/user/lib/%.o: user/lib/%.c $(USER_LIB_H)
	@mkdir -p $(dir $@)
	$(call msg,UCC,$<)
	$(Q)$(USER_CC) $(USER_CFLAGS) -c $< -o $@

$(BUILD)/user/tls/%.o: user/tls/%.c $(TLS_H)
	@mkdir -p $(dir $@)
	$(call msg,UCC,$<)
	$(Q)$(USER_CC) $(USER_CFLAGS) -c $< -o $@

$(BUILD)/user/cmd/net.o: $(TLS_H)

$(DCMD): $(DCMD_OBJS) $(USER_LIB_OBJS) $(TLS_OBJS)
	@mkdir -p $(dir $@)
	$(call msg,ULD,$@)
	$(Q)$(USER_CC) $(USER_CFLAGS) $^ -o $@

$(BUILD)/user/sh/%.o: user/sh/%.c user/sh/sh.h $(USER_LIB_H)
	@mkdir -p $(dir $@)
	$(call msg,UCC,$<)
	$(Q)$(USER_CC) $(USER_CFLAGS) -c $< -o $@

$(DSH): $(DSH_OBJS) $(USER_LIB_OBJS)
	@mkdir -p $(dir $@)
	$(call msg,ULD,$@)
	$(Q)$(USER_CC) $(USER_CFLAGS) $^ -o $@

$(USER_TESTS32): $(BUILD)/user/test/%: user/tests32/%.c
	@mkdir -p $(dir $@)
	$(call msg,CC32,$<)
	$(Q)$(CC) --target=i386-linux-gnu -m32 -O2 -Wall -Wextra -Werror -ffreestanding -fno-builtin -nostdlib -static \
	    -fno-pic -fno-stack-protector -mno-sse -fuse-ld=lld $< -o $@

# The settings test compiles the settings code into itself.
$(BUILD)/user/test/settings: $(wildcard user/settings/*.c user/settings/*.h)
$(BUILD)/user/test/%: user/tests/%.c $(USER_LIB_H)
	@mkdir -p $(dir $@)
	$(call msg,UCC,$<)
	$(Q)$(USER_CC) $(USER_CFLAGS) $< -o $@

$(BUILD)/user/sbin/%: user/sbin/%.c
	@mkdir -p $(dir $@)
	$(call msg,UCC,$<)
	$(Q)$(USER_CC) $(USER_CFLAGS) $< -o $@

# ditto (ditto update, ditto install): SHA-256 and Ed25519 from the TLS code, the disk layout
# from boot/, the GPT from user/sbin/gpt.h.
$(BUILD)/user/sbin/ditto: user/sbin/ditto.c user/sbin/install.h user/sbin/bundle.h user/sbin/gpt.h boot/bootfmt.h $(BUILD)/user/tls/sha2.o $(BUILD)/user/tls/ed25519.o $(USER_LIB_H)
	@mkdir -p $(dir $@)
	$(call msg,UCC,$<)
	$(Q)$(USER_CC) $(USER_CFLAGS) $< $(BUILD)/user/tls/sha2.o $(BUILD)/user/tls/ed25519.o -o $@

# sudo is set-user-id root in the image (mkcpio keeps the mode; every
# entry is root's): user/sbin/sudo.c.
$(BUILD)/user/sbin/sudo: user/sbin/sudo.c
	@mkdir -p $(dir $@)
	$(call msg,UCC,$<)
	$(Q)$(USER_CC) $(USER_CFLAGS) $< -o $@ && chmod 4755 $@

# init includes the disk root's setup
$(BUILD)/user/sbin/init: user/sbin/rootsetup.h

# Windows programs (user/w64): winrun loads a 64-bit Windows .exe and
# answers its calls into kernel32, ntdll and the other system DLLs.  The
# table of those functions is made from the sources by tools/w64exports.c.
W64_SRCS   := $(sort $(wildcard user/w64/*.c))
W64_OBJS   := $(patsubst user/w64/%.c,$(BUILD)/user/w64/%.o,$(W64_SRCS)) $(BUILD)/user/w64/vkthunk32.o
W64_H      := $(wildcard user/w64/*.h)

# The 32-bit side of vulkan-1.dll (user/w64/vulkan32.c): its conversions
# are written from the Khronos headers by tools/vkgen32.c, with a .def for
# the 32-bit test's import library.
VK_HEADERS := user/w64/inc/vulkan/vulkan_core.h user/w64/inc/vulkan/vulkan_win32.h \
	$(sort $(wildcard user/w64/inc/vulkan/vk_video/*.h))
VKTHUNK32  := $(BUILD)/user/w64/vkthunk32.c
VK32_DEF   := $(BUILD)/user/w64/vulkan-1-32.def
$(VKTHUNK32) $(VK32_DEF) &: $(VK_HEADERS) $(TOOLS_DIR)/vkgen32
	@mkdir -p $(dir $@)
	$(call msg,GEN,$(VKTHUNK32))
	$(Q)$(TOOLS_DIR)/vkgen32 $(VKTHUNK32) $(VK32_DEF) $(VK_HEADERS)
$(BUILD)/user/w64/vkthunk32.o: $(VKTHUNK32) $(W64_H)
	$(call msg,UCC,$<)
	$(Q)$(USER_CC) $(USER_CFLAGS) -Iuser/w64 -c $< -o $@

$(BUILD)/user/w64/exports.inc: $(filter-out user/w64/exports.c,$(W64_SRCS)) $(TOOLS_DIR)/w64exports
	@mkdir -p $(dir $@)
	$(call msg,GEN,$@)
	$(Q)$(TOOLS_DIR)/w64exports $(filter %.c,$^) > $@.tmp && mv $@.tmp $@

$(BUILD)/user/w64/exports.o: $(BUILD)/user/w64/exports.inc

$(BUILD)/user/w64/%.o: user/w64/%.c $(W64_H)
	@mkdir -p $(dir $@)
	$(call msg,UCC,$<)
	$(Q)$(USER_CC) $(USER_CFLAGS) -I$(BUILD)/user/w64 -Iuser/win -c $< -o $@

# winrun loads far above 0x400000, which Windows programs built without
# relocations (MinGW's default) must have for themselves.
WINRUN_BASE := 0x7e0000000000
$(WINRUN): $(W64_OBJS) $(TLS_OBJS) $(BUILD)/user/win/dwin.o $(BUILD)/user/win/gfx.o $(USER_PROGRAMS_LINK_DEP)
	@mkdir -p $(dir $@)
	$(call msg,ULD,$@)
	$(Q)$(USER_CC) $(USER_CFLAGS) -Wl,-Ttext-segment=$(WINRUN_BASE) $(W64_OBJS) $(TLS_OBJS) $(BUILD)/user/win/dwin.o $(BUILD)/user/win/gfx.o -lm -o $@

winrun: $(WINRUN)

# winrun-linux: the same winrun built against this machine's C library
# (glibc, as the Linux programs on Ditto's root disk use it), so that it can
# load Linux libraries: vulkan-1.dll passes Vulkan to the Linux loader
# (user/w64/vulkan.c).  The plain winrun hands a program that draws with
# Vulkan or Direct3D to it before the program starts; it lives in
# /lib/ditto and runs where the root disk brings glibc.
WINRUN_LINUX := $(BUILD)/user/w64/winrun-linux
W64L_DIR     := $(BUILD)/user/w64/linux
W64L_SRCS    := $(W64_SRCS) $(TLS_SRCS) user/win/dwin.c user/win/gfx.c
DITTO_ROOT_GLIBC ?= 2.35
GLIBC_PINS   := $(W64L_DIR)/glibc-pins-$(DITTO_ROOT_GLIBC).h
W64L_OBJS    := $(addprefix $(W64L_DIR)/,$(notdir $(W64L_SRCS:.c=.o))) $(W64L_DIR)/vkthunk32.o
W64L_CFLAGS  := -std=gnu11 -D_GNU_SOURCE -O2 -g -fPIE -Wall -Wextra $(WERROR) -Wno-unused-parameter -Wno-sign-compare \
	-Iuser/lib -Ikernel/include/uapi -I$(BUILD)/user/w64 -Iuser/win \
	-include user/w64/linux-glibc.h -I$(W64L_DIR) -DGLIBC_PINS_H='"glibc-pins-$(DITTO_ROOT_GLIBC).h"'
$(W64L_DIR)/exports.o: $(BUILD)/user/w64/exports.inc
$(W64L_DIR)/vkthunk32.o: $(VKTHUNK32) $(W64_H)
	@mkdir -p $(dir $@)
	$(call msg,HOSTCC,$@)
	$(Q)$(HOST_CC) $(W64L_CFLAGS) -Iuser/w64 -c $< -o $@
$(W64L_DIR)/%.o: user/w64/%.c $(W64_H)
	@mkdir -p $(dir $@)
	$(call msg,HOSTCC,$@)
	$(Q)$(HOST_CC) $(W64L_CFLAGS) -c $< -o $@
$(W64L_DIR)/%.o: user/tls/%.c
	@mkdir -p $(dir $@)
	$(call msg,HOSTCC,$@)
	$(Q)$(HOST_CC) $(W64L_CFLAGS) -c $< -o $@
$(W64L_DIR)/%.o: user/win/%.c $(wildcard user/win/*.h)
	@mkdir -p $(dir $@)
	$(call msg,HOSTCC,$@)
	$(Q)$(HOST_CC) $(W64L_CFLAGS) -c $< -o $@
$(W64L_OBJS): $(GLIBC_PINS) user/w64/linux-glibc.h
$(WINRUN_LINUX): $(W64L_OBJS) $(TOOLS_DIR)/glibcver
	$(call msg,HOSTLD,$@)
	$(Q)$(HOST_CC) -pie $(W64L_OBJS) -ldl -lpthread -lm -o $@.new
	$(Q)$(TOOLS_DIR)/glibcver check $(DITTO_ROOT_GLIBC) $@.new
	$(Q)mv $@.new $@
winrun-linux: $(WINRUN_LINUX)

# DittoFS tools (user/fs): mkfs.dittofs and fsck.dittofs, built for Ditto
# and for the build machine from the same source and the kernel's
# on-disk format header.
DFS_TOOLS     := mkfs.dittofs fsck.dittofs
DFS_TOOL_DEPS := user/fs/dfslib.c user/fs/dfslib.h kernel/lib/crc32c.c kernel/include/fs/dittofs.h \
	kernel/include/lib/crc32c.h $(USER_LIB_H)
DFS_TOOL_SRCS  = user/fs/$(patsubst %.dittofs,%,$(notdir $@)).c user/fs/dfslib.c kernel/lib/crc32c.c
DFS_SBIN      := $(addprefix $(BUILD)/user/sbin/,$(DFS_TOOLS))
DFS_HOST      := $(addprefix $(BUILD)/host/,$(DFS_TOOLS))
HOST_CC       ?= cc
HOST_CFLAGS   := -std=gnu11 -D_GNU_SOURCE -O2 -g -Wall -Wextra $(WERROR) -Wno-unused-parameter \
	-Wno-sign-compare -Iuser/lib -Ikernel/include

# The oldest glibc a Ditto root disk is taken to have.  mkrootfs copies the
# build machine's own Ubuntu, so a root has that Ubuntu's glibc (22.04's
# 2.35 or later), while winrun-linux is built against whatever glibc the
# build machine has (an Arch laptop's can be newer than any Ubuntu's).  So
# winrun-linux asks for no glibc function version newer than this: the
# pins tools/glibcver makes from the build machine's libc and libm
# (user/w64/linux-glibc.h includes them), and a check of the linked file.
# check-root and check-win check every ELF file of the image the same way.
# (DITTO_ROOT_GLIBC and GLIBC_PINS are set with winrun-linux above.)
HOST_GLIBC_SO = $(wildcard $(foreach l,libc.so.6 libm.so.6,$(shell $(HOST_CC) -print-file-name=$(l) 2>/dev/null)))
$(GLIBC_PINS): $(TOOLS_DIR)/glibcver $(HOST_GLIBC_SO)
	@mkdir -p $(dir $@)
	$(call msg,GEN,$@)
	$(Q)$(TOOLS_DIR)/glibcver pins $(DITTO_ROOT_GLIBC) $(HOST_GLIBC_SO) > $@.new && mv $@.new $@

$(BUILD)/user/sbin/%.dittofs: user/fs/%.c $(DFS_TOOL_DEPS)
	@mkdir -p $(dir $@)
	$(call msg,UCC,$@)
	$(Q)$(USER_CC) $(USER_CFLAGS) -Ikernel/include $(DFS_TOOL_SRCS) -o $@

$(BUILD)/host/%.dittofs: user/fs/%.c $(DFS_TOOL_DEPS)
	@mkdir -p $(dir $@)
	$(call msg,HOSTCC,$@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(DFS_TOOL_SRCS) -o $@

host-tools: $(DFS_HOST) $(BUILD)/host/cryptocheck $(BUILD)/host/tlsclient

# The OS-agnostic core of NVIDIA's open kernel modules (nv-kernel.o) from a
# checkout of open-gpu-kernel-modules, with Ditto's compiler and without
# NVIDIA's own build scripts (tools/nvcore.sh, docs/nvidia.md):
#     make nvidia-core NVSRC=../open-gpu-kernel-modules
nvidia-core:
	@test -n "$(NVSRC)" || { echo "make nvidia-core NVSRC=<open-gpu-kernel-modules checkout>"; exit 1; }
	sh tools/nvcore.sh $(NVSRC) $(BUILD)/nvidia
# The same for nvidia-modeset (NVKMS, nv-modeset-kernel.o; tools/nvmodeset.sh).
nvidia-modeset-core:
	@test -n "$(NVSRC)" || { echo "make nvidia-modeset-core NVSRC=<open-gpu-kernel-modules checkout>"; exit 1; }
	sh tools/nvmodeset.sh $(NVSRC) $(BUILD)/nvidia

# the TLS code on the build machine, for tools/tlstest.c
$(BUILD)/host/cryptocheck: user/tls/test/cryptocheck.c user/tls/sha2.c user/tls/aead.c user/tls/x25519.c user/tls/pk.c $(TLS_H)
	@mkdir -p $(dir $@)
	$(call msg,HOSTCC,$@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(filter %.c,$^) -o $@

$(BUILD)/host/tlsclient: user/tls/test/tlsclient.c $(TLS_SRCS) $(TLS_H)
	@mkdir -p $(dir $@)
	$(call msg,HOSTCC,$@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(filter %.c,$^) -o $@

# tools/tlstest.c holds the TLS code against OpenSSL: its libcrypto and
# libssl (with their headers: libssl-dev) and the openssl command.
HAVE_OPENSSL = printf '%s\n' '\#include <openssl/ssl.h>' | $(HOST_CC) -E -x c - >/dev/null 2>&1
$(TOOLS_DIR)/tlstest: tools/tlstest.c tools/vm.c tools/vm.h tools/tool.c tools/tool.h
	@mkdir -p $(dir $@)
	$(call msg,HOSTCC,$@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(filter %.c,$^) -o $@ -lssl -lcrypto -lpthread -lm

# The cryptography against OpenSSL's libcrypto, then the TLS client
# against OpenSSL's server and broken fake servers, on the build machine
# (tools/tlstest.c).
check-crypto: $(BUILD)/host/cryptocheck $(BUILD)/host/tlsclient
	@if $(HAVE_OPENSSL) && command -v openssl >/dev/null; then \
	    { $(MAKE) --no-print-directory -q $(TOOLS_DIR)/tlstest || $(MAKE) --no-print-directory $(TOOLS_DIR)/tlstest; } && \
	    timeout 900 $(TOOLS_DIR)/tlstest crypto $(BUILD)/host/cryptocheck && \
	    timeout 900 $(TOOLS_DIR)/tlstest client $(BUILD)/host/tlsclient; \
	else echo "check-crypto: skipped (needs OpenSSL's headers, libssl-dev, and the openssl command)"; fi

# fetch https:// and tls inside Ditto, against servers on the build
# machine with a test root (tools/tlstest.c vm).
check-tls: kernel $(BUILD)/ditto-initramfs.cpio
	@if $(HAVE_OPENSSL); then \
	    { $(MAKE) --no-print-directory -q $(TOOLS_DIR)/tlstest || $(MAKE) --no-print-directory $(TOOLS_DIR)/tlstest; } && \
	    QEMU="$(QEMU)" timeout 900 $(TOOLS_DIR)/tlstest vm $(BUILD)/ditto.bin $(BUILD)/ditto-initramfs.cpio; \
	else echo "check-tls: skipped (needs OpenSSL's headers, libssl-dev)"; fi

# mkfs.dittofs and fsck.dittofs against damaged images (tools/dfstest.c).
check-fs: $(DFS_HOST) $(TOOLS_DIR)/dfstest
	@$(TOOLS_DIR)/dfstest $(BUILD)/host

# SATA disks and a CD drive on QEMU's ICH9 AHCI controller, in a pc and a
# q35 machine (tools/ahcitest.c).
check-ahci: kernel $(BUILD)/ditto-initramfs.cpio $(DFS_HOST) $(TOOLS_DIR)/ahcitest $(TOOLS_DIR)/mkiso
	@QEMU="$(QEMU)" timeout 900 $(TOOLS_DIR)/ahcitest $(BUILD)/ditto.bin $(BUILD)/ditto-initramfs.cpio $(BUILD)/host

# NVMe SSDs: 512-byte and 4K-block disks, partitions, DittoFS, dd across
# block edges, a clean shutdown, four CPUs, q35 (tools/nvmetest.c).
check-nvme: kernel $(BUILD)/ditto-initramfs.cpio $(DFS_HOST) $(TOOLS_DIR)/nvmetest
	@QEMU="$(QEMU)" timeout 900 $(TOOLS_DIR)/nvmetest $(BUILD)/ditto.bin $(BUILD)/ditto-initramfs.cpio $(BUILD)/host

# USB on xHCI with no PS/2 controller: keyboard (typing, Caps Lock, Hangul,
# key repeat), mouse, tablet, a hub, SuperSpeed and 4K-block disks, DittoFS,
# unplugging and plugging in, NEC's controller on q35 (tools/usbtest.c).
check-usb: kernel $(BUILD)/ditto-initramfs.cpio $(DFS_HOST) $(TOOLS_DIR)/usbtest
	@QEMU="$(QEMU)" timeout 900 $(TOOLS_DIR)/usbtest $(BUILD)/ditto.bin $(BUILD)/ditto-initramfs.cpio $(BUILD)/host

# ditto-diag and the kernel files it reads (tools/diagtest.c).
check-diag: kernel $(BUILD)/ditto-initramfs.cpio $(TOOLS_DIR)/diagtest
	@QEMU="$(QEMU)" timeout 600 $(TOOLS_DIR)/diagtest $(BUILD)/ditto.bin $(BUILD)/ditto-initramfs.cpio

# DittoFS on a virtio disk: two boots, then crashes (tools/disktest.c).
check-disk: kernel $(BUILD)/test-initramfs.cpio $(DFS_HOST) $(TOOLS_DIR)/disktest
	@QEMU="$(QEMU)" QEMU_FLAGS="$(QEMU_FLAGS)" $(TOOLS_DIR)/disktest $(BUILD)/ditto.bin \
	    $(BUILD)/test-initramfs.cpio $(BUILD)/host

# ext2, ext3 and ext4 disks made by the host's mke2fs: Ditto mounts them,
# runs fsstress (a static Linux program, tools/fsstress.c) from the disk,
# and e2fsck -fn must find them clean afterwards (tools/ext4test.c).
$(FSSTRESS): tools/fsstress.c
	$(call msg,MUSL,$@)
	$(Q)mkdir -p $(dir $@) && musl-gcc -static -O2 -Wall -Wextra -o $@ $<

check-ext4: kernel $(DITTO_CPIO) $(FSSTRESS) $(TOOLS_DIR)/ext4test
	@timeout 900 $(TOOLS_DIR)/ext4test $(BUILD)/ditto.bin $(DITTO_CPIO) $(FSSTRESS)

# FAT12/16/32 against QEMU's vvfat, busybox mkdosfs and tools/fatcheck.c.
check-fat: kernel $(DITTO_CPIO) $(FSSTRESS) $(TOOLS_DIR)/fattest $(TOOLS_DIR)/fatcheck
	@timeout 900 $(TOOLS_DIR)/fattest $(BUILD)/ditto.bin $(DITTO_CPIO) $(FSSTRESS)

# exFAT read and write, against tools/mkexfat.c and tools/exfatcheck.c.
check-exfat: kernel $(DITTO_CPIO) $(FSSTRESS) $(TOOLS_DIR)/exfattest $(TOOLS_DIR)/mkexfat $(TOOLS_DIR)/exfatcheck
	@timeout 1500 $(TOOLS_DIR)/exfattest $(BUILD)/ditto.bin $(DITTO_CPIO) $(FSSTRESS)

# NTFS from tools/mkntfs.c, read-only, cross-checked with tools/ntfs.c (ntfsls).
check-ntfs: kernel $(DITTO_CPIO) $(FSSTRESS) $(TOOLS_DIR)/ntfstest $(TOOLS_DIR)/mkntfs $(TOOLS_DIR)/ntfsls
	@timeout 1800 $(TOOLS_DIR)/ntfstest $(BUILD)/ditto.bin $(DITTO_CPIO) $(FSSTRESS)

# ISO 9660 (Rock Ridge, Joliet, plain) from tools/mkiso.c, read-only.
check-iso: kernel $(DITTO_CPIO) $(FSSTRESS) $(TOOLS_DIR)/isotest $(TOOLS_DIR)/mkiso
	@timeout 900 $(TOOLS_DIR)/isotest $(BUILD)/ditto.bin $(DITTO_CPIO) $(FSSTRESS)

# fish, the login shell: Ubuntu's own packages, which the build host does
# not have, fetched from Ubuntu's archive and checked against the hashes of
# its signed index.  mkrootfs unpacks them onto the test and dist disks
# (FISH_DEBS); without the network the tests leave fish out.
FISH_VERSION := 3.7.0-1
FISH_URL     := http://archive.ubuntu.com/ubuntu/pool/universe/f/fish
FISH_DEBS    := $(BUILD)/debs/fish_$(FISH_VERSION)_amd64.deb $(BUILD)/debs/fish-common_$(FISH_VERSION)_all.deb
FISH_SHA256  := da21699b9750e8d90b7306192267e72900c1d51c1849b4fa1a680363a8d50cde \
                38fdb2f1a820e65b93d6ef99063e8d070998eb70c34e2ddacf35294ddbf935a4
fish-debs:
	@mkdir -p $(BUILD)/debs; set -- $(FISH_SHA256); for f in $(FISH_DEBS); do \
	    if [ ! -s "$$f" ]; then curl -fsS -o "$$f.part" "$(FISH_URL)/$$(basename $$f)" && \
	        echo "$$1  $$f.part" | sha256sum -c --quiet - && mv "$$f.part" "$$f" || \
	        { rm -f "$$f.part"; echo "fish-debs: $$(basename $$f)를 받지 못했습니다 (fish 없이 시험합니다)"; }; fi; shift; done
	@$(MAKE) -s fuse-debs
export FISH_DEBS := $(abspath $(FISH_DEBS))

# FUSE, for AppImages: Ubuntu's fuse3 (fusermount3, set-user-id root, through
# which users mount), libfuse3 and libfuse2 (AppImages made with the old
# runtime load libfuse.so.2), fetched with fish (the same checks) and put on
# the test and dist disks by mkrootfs (FUSE_DEBS).  For check-fuse only
# (SQUASHFUSE_DEBS): squashfuse and its library, and sshfs with OpenSSH's
# sftp-server, which it talks to over a pipe in place of ssh (every write
# operation through libfuse3, no network).
UBUNTU_POOL  := http://archive.ubuntu.com/ubuntu/pool
FUSE_FILES   := main/f/fuse3/fuse3_3.14.0-5build1_amd64.deb main/f/fuse3/libfuse3-3_3.14.0-5build1_amd64.deb \
                universe/f/fuse/libfuse2t64_2.9.9-8.1build1_amd64.deb
FUSE_SHA256  := 1e5580eeb72e830f0b242254b2438669a94c9912abf1e2f188b2992f188cc995 \
                3042159c6d7d4dcb3df9d49cd21e49ecb57f4ba8c4153a72102f512a4fc534a2 \
                42919b326576c6c5cde85f4748092351c13b1b365c8793adb926b9c11cd5b22d
SQFUSE_FILES := universe/s/squashfuse/squashfuse_0.5.0-2build1_amd64.deb \
                universe/s/squashfuse/libsquashfuse0_0.5.0-2build1_amd64.deb \
                universe/s/sshfs-fuse/sshfs_3.7.3-1.1build3_amd64.deb \
                main/o/openssh/openssh-sftp-server_9.6p1-3ubuntu13.20_amd64.deb
SQFUSE_SHA256 := 5c423daf90b9821c9dcc214ea9fcf130e5727040d5de7bb728493dc6e4ea7a70 \
                 19594e096e5772165df1ecb4382f63c1b267cf14703c15ee02011b503d0715b3 \
                 9f61fe87df1cbb924b6a02b7f1a3b5bf8ad57076f25d691a1e29ae9e880f93bd \
                 111fb22cab9abf220b681f97eefa195ccfacef7d85561772ecef22e88db2d7bb
FUSE_DEBS    := $(addprefix $(BUILD)/debs/,$(notdir $(FUSE_FILES)))
SQUASHFUSE_DEBS := $(addprefix $(BUILD)/debs/,$(notdir $(SQFUSE_FILES)))
fuse-debs:
	@mkdir -p $(BUILD)/debs; set -- $(FUSE_SHA256) $(SQFUSE_SHA256); for p in $(FUSE_FILES) $(SQFUSE_FILES); do \
	    f=$(BUILD)/debs/$$(basename $$p); \
	    if [ ! -s "$$f" ]; then curl -fsS -o "$$f.part" "$(UBUNTU_POOL)/$$p" && \
	        echo "$$1  $$f.part" | sha256sum -c --quiet - && mv "$$f.part" "$$f" || \
	        { rm -f "$$f.part"; echo "fuse-debs: $$(basename $$f)를 받지 못했습니다 (FUSE 없이 시험합니다)"; }; fi; shift; done
export FUSE_DEBS := $(abspath $(FUSE_DEBS))
export SQUASHFUSE_DEBS := $(abspath $(SQUASHFUSE_DEBS))

# The sandboxes of real programs (tools/sbxtest.c): Ubuntu's bubblewrap,
# unmodified, run by the user on the one tree (every namespace, a read-only
# /, a /dev and /proc of its own), and with FIREFOX=firefox.tar.xz Firefox
# headless with its sandboxes on.  The package is fetched once (the build
# host need not have it); without it the test is skipped.
BWRAP_DEB    := $(BUILD)/debs/bubblewrap_0.9.0-1ubuntu0.3_amd64.deb
BWRAP_URL    := http://archive.ubuntu.com/ubuntu/pool/main/b/bubblewrap
BWRAP_SHA256 := 2461f1beee9cb04c8942739fe1a2b37e7b7c2a3d518f0779dc75f9245baa3094
bwrap-deb:
	@mkdir -p $(BUILD)/debs; f=$(BWRAP_DEB); if [ ! -s "$$f" ]; then \
	    curl -fsS -o "$$f.part" "$(BWRAP_URL)/$$(basename $$f)" && \
	    echo "$(BWRAP_SHA256)  $$f.part" | sha256sum -c --quiet - && mv "$$f.part" "$$f" || \
	    { rm -f "$$f.part"; echo "bwrap-deb: $$(basename $$f)를 받지 못했습니다"; }; fi
check-sandbox: kernel $(DITTO_CPIO) $(TOOLS_DIR)/mkrootfs $(TOOLS_DIR)/sbxtest
	@$(MAKE) -s bwrap-deb; timeout 2400 $(TOOLS_DIR)/sbxtest $(BUILD)/ditto.bin $(DITTO_CPIO) $(BWRAP_DEB) $(FIREFOX)

# Unmodified Ubuntu programs (python3, gcc, git, perl, vim, ...) from an ext4 disk, in a chroot.
check-linux: kernel $(DITTO_CPIO) $(TOOLS_DIR)/mkrootfs $(TOOLS_DIR)/linuxtest
	@$(MAKE) -s fish-debs; timeout 2400 $(TOOLS_DIR)/linuxtest $(BUILD)/ditto.bin $(DITTO_CPIO)

# The root on the disk (user/sbin/init.c, rootsetup.h): moving an old
# Linux programs' partition into the one tree, keeping changes across
# boots, ditto.root=ram, and coming up from the image when it is damaged.
check-root: kernel $(DITTO_CPIO) $(BOOT_MBR) $(BOOT_LOADER) $(TOOLS_DIR)/mkrootfs $(TOOLS_DIR)/mkdisk $(TOOLS_DIR)/roottest $(TOOLS_DIR)/glibcver
	@$(TOOLS_DIR)/glibcver check-cpio $(DITTO_ROOT_GLIBC) $(DITTO_CPIO)
	@$(MAKE) --no-print-directory $(BOOT_MBR) $(BOOT_LOADER) > /dev/null
	@$(MAKE) -s fish-debs; timeout 2400 $(TOOLS_DIR)/roottest $(BUILD)/ditto.bin $(DITTO_CPIO) $(BOOT_MBR) $(BOOT_LOADER)

# Ubuntu's sudo, su, login, passwd, chpasswd, chsh and useradd through PAM
# (tools/pamtest.c), with passwords set by them and by the Settings app.
check-pam: kernel $(DITTO_CPIO) $(BOOT_MBR) $(BOOT_LOADER) $(TOOLS_DIR)/mkrootfs $(TOOLS_DIR)/mkdisk $(TOOLS_DIR)/pamtest
	@$(MAKE) --no-print-directory $(BOOT_MBR) $(BOOT_LOADER) > /dev/null
	@timeout 1800 $(TOOLS_DIR)/pamtest $(BUILD)/ditto.bin $(DITTO_CPIO) $(BOOT_MBR) $(BOOT_LOADER)

# pkg (apt and dpkg on the Linux programs' disk) installing from a local archive.
check-apt: kernel $(DITTO_CPIO) $(BOOT_MBR) $(BOOT_LOADER) $(TOOLS_DIR)/mkrootfs $(TOOLS_DIR)/mkdisk $(TOOLS_DIR)/apttest
	@$(MAKE) --no-print-directory $(BOOT_MBR) $(BOOT_LOADER) > /dev/null
	@$(MAKE) -s fish-debs; timeout 2400 $(TOOLS_DIR)/apttest $(BUILD)/ditto.bin $(DITTO_CPIO) $(BOOT_MBR) $(BOOT_LOADER)

# pkg's Arch repositories and AUR (rootfs/lib/ditto/pkg-arch) against stand-ins served
# from this machine (tools/aurtest.c).  AUR_DEBS: a folder with Debian's pacman,
# makepkg, libalpm, fakeroot, bsdtar and zstd packages; by default they are
# fetched once with apt-get download into build/aur-debs.
AUR_DEB_NAMES := pacman-package-manager makepkg libalpm13t64 fakeroot libfakeroot libarchive-tools zstd
AUR_DEBS ?= $(BUILD)/aur-debs
check-aur: kernel $(DITTO_CPIO) $(BOOT_MBR) $(BOOT_LOADER) $(TOOLS_DIR)/mkrootfs $(TOOLS_DIR)/mkdisk $(TOOLS_DIR)/aurtest
	@$(MAKE) --no-print-directory $(BOOT_MBR) $(BOOT_LOADER) > /dev/null
	@if [ ! -e $(AUR_DEBS)/.got ] && [ "$(AUR_DEBS)" = "$(BUILD)/aur-debs" ]; then \
	    mkdir -p $(AUR_DEBS) && (cd $(AUR_DEBS) && apt-get download $(AUR_DEB_NAMES) > /dev/null 2>&1) && \
	    touch $(AUR_DEBS)/.got || echo "check-aur: could not fetch $(AUR_DEB_NAMES)"; fi
	@AUR_DEBS=$(abspath $(AUR_DEBS)) timeout 5400 $(TOOLS_DIR)/aurtest $(BUILD)/ditto.bin $(DITTO_CPIO) $(BOOT_MBR) $(BOOT_LOADER)


# X programs through dwl and Xwayland (tools/xwltest.c).  XWAYLAND_DEBS names
# Ubuntu's xwayland package and libxcvt0 (the build host does not have
# them); without it the test is skipped.  The X program, tools/x11/xclient.c,
# is built here for the Linux disk.
XCLIENT := $(TOOLS_DIR)/xclient
$(XCLIENT): tools/x11/xclient.c
	@mkdir -p $(dir $@)
	$(call msg,HOSTCC,$@)
	$(Q)gcc -O2 -Wall -static $< -o $@
check-xwayland: kernel $(DITTO_CPIO) $(TOOLS_DIR)/mkrootfs $(TOOLS_DIR)/xwltest $(XCLIENT)
	@timeout 1200 $(TOOLS_DIR)/xwltest $(BUILD)/ditto.bin $(DITTO_CPIO) $(XCLIENT)

# Vulkan drawn by the CPU (Mesa's lavapipe) on the root disk: vulkaninfo,
# and vkcube through dwl (Wayland) and Xwayland (XCB), with how fast it
# draws (tools/vktest.c), and a Windows program drawing with Vulkan
# through winrun's vulkan-1.dll (vkcheck.exe, and vkcheck32.exe through
# the 32-bit one, when clang and lld-link are here).  VULKAN_DEBS: Ubuntu's mesa-vulkan-drivers,
# vulkan-tools, xwayland and libxcvt0 (the build host does not have
# them); by default they are fetched once with apt-get download into
# build/vulkan-debs.  Without them the test is skipped.
VULKAN_DEB_NAMES := mesa-vulkan-drivers vulkan-tools xwayland libxcvt0
VULKAN_DEBS_DIR ?= $(BUILD)/vulkan-debs
vulkan-debs:
	@if [ -z "$(VULKAN_DEBS)" ] && [ ! -e $(VULKAN_DEBS_DIR)/.got ]; then \
	    mkdir -p $(VULKAN_DEBS_DIR) && (cd $(VULKAN_DEBS_DIR) && apt-get download $(VULKAN_DEB_NAMES) > /dev/null 2>&1) && \
	    touch $(VULKAN_DEBS_DIR)/.got || echo "vulkan-debs: could not fetch $(VULKAN_DEB_NAMES)"; fi
VULKAN_DEBS_GOT = d="$(VULKAN_DEBS)"; [ -n "$$d" ] || d="$$(ls $(abspath $(VULKAN_DEBS_DIR))/*.deb 2>/dev/null | tr "\n" " ")"
check-vulkan: kernel $(DITTO_CPIO) $(TOOLS_DIR)/mkrootfs $(TOOLS_DIR)/vktest vulkan-debs
	@$(VULKAN_DEBS_GOT); \
	    $(if $(HAVE_PE),$(MAKE) --no-print-directory $(PE_VKCHECK) $(PE_VKCHECK32) $(PE_VKLOAD) && )\
	    VULKAN_DEBS="$$d" timeout 2400 $(TOOLS_DIR)/vktest $(BUILD)/ditto.bin $(DITTO_CPIO) $(if $(HAVE_PE),$(PE_VKCHECK) vkcheck32=$(PE_VKCHECK32) vkload=$(PE_VKLOAD))

# Direct3D 11 and 9 by DXVK (the d3d11.dll, dxgi.dll and d3d9.dll of its
# release, beside d3dcheck.exe and d3d9check.exe) on winrun's vulkan-1.dll,
# on check-vulkan's root disk (tools/vktest.c --windows-only), for x64 and
# for 32-bit Windows (DXVK's x32 DLLs, d3dcheck32.exe and d3d9check32.exe,
# through pe32.c's call layer).  DXVK_DIR, DXVK32_DIR: the folders of those
# DLLs; by default DXVK's release is fetched once into build/dxvk.  DXVK
# (zlib licence) is only used by this test, not put in Ditto's images.
DXVK_VERSION ?= 2.7.1
DXVK_DIR ?= $(BUILD)/dxvk/dxvk-$(DXVK_VERSION)/x64
DXVK32_DIR ?= $(BUILD)/dxvk/dxvk-$(DXVK_VERSION)/x32
check-dxvk: kernel $(DITTO_CPIO) $(TOOLS_DIR)/mkrootfs $(TOOLS_DIR)/vktest vulkan-debs
	@if [ ! -e $(DXVK_DIR)/d3d11.dll ] && [ ! -e $(BUILD)/dxvk/.tried ]; then \
	    mkdir -p $(BUILD)/dxvk && touch $(BUILD)/dxvk/.tried && \
	    curl -sSfL -o $(BUILD)/dxvk/dxvk.tar.gz \
	        https://github.com/doitsujin/dxvk/releases/download/v$(DXVK_VERSION)/dxvk-$(DXVK_VERSION).tar.gz && \
	    tar xzf $(BUILD)/dxvk/dxvk.tar.gz -C $(BUILD)/dxvk || echo "check-dxvk: could not fetch DXVK $(DXVK_VERSION)"; fi
	@if [ -z "$(HAVE_PE)" ] || [ ! -e $(DXVK_DIR)/d3d11.dll ]; then echo "check-dxvk: skipped (needs clang, lld-link and DXVK)"; \
	else $(VULKAN_DEBS_GOT); $(MAKE) --no-print-directory $(PE_D3DCHECK) $(PE_D3D9CHECK) $(PE_D3DCHECK32) $(PE_D3D9CHECK32) && \
	    VULKAN_DEBS="$$d" timeout 3000 $(TOOLS_DIR)/vktest $(BUILD)/ditto.bin $(DITTO_CPIO) \
	        d3dcheck=$(PE_D3DCHECK) d3d9check=$(PE_D3D9CHECK) dxvk=$(abspath $(DXVK_DIR)) \
	        $$([ -e $(DXVK32_DIR)/d3d9.dll ] && echo d3dcheck32=$(PE_D3DCHECK32) d3d9check32=$(PE_D3D9CHECK32) \
	            dxvk32=$(abspath $(DXVK32_DIR))) \
	        --windows-only; fi
# Linux's BusyBox, unmodified, for the shell tests (user/tests/busybox.c):
# the build host's static binary (Ubuntu: busybox-static) with a link per
# applet.  Optional; without it those cases are skipped.  It is used only
# in the test image and is not part of Ditto (BusyBox is GPL-2.0).
BUSYBOX ?= $(firstword $(wildcard /bin/busybox /usr/bin/busybox))
BUSYBOX_APPLETS := $(if $(BUSYBOX),$(filter-out busybox,$(shell $(BUSYBOX) --list 2>/dev/null)))
SH_TESTS := $(sort $(wildcard user/tests/sh/*.sh))
# Files every Ditto image carries, such as /etc/passwd.
ROOTFS_FILES := $(sort $(shell find rootfs -type f))
# Ditto's system folder, /lib/ditto, also reached as /usr/lib/ditto (the
# path that works on a disk root too, where /lib is /usr/lib): its scripts,
# bin/ and sbin/ (the image's programs), and first/, the commands that come
# before the Linux programs' in PATH because only Ditto's know its kernel
# (mount), start a Linux program the Ditto way (firefox), or let the
# desktop user, who has no password, change their own login shell and take
# a short name (chsh -s fish).  sudo is not among them: Ubuntu's, through
# PAM, wins once a package installs it, and Ditto's is the /usr/bin/sudo
# link until then.  See
# user/sbin/rootsetup.h and docs/filesystems.md.
DITTO_FIRST := mount umount dmesg reboot poweroff halt ifconfig route netstat ping dhcp hwinfo firefox claude chsh
DITTO_DIRS  := usr/lib/ usr/lib/ditto@../../lib/ditto lib/ditto/bin@../../bin lib/ditto/sbin@../../sbin \
	lib/ditto/first/ $(foreach c,$(DITTO_FIRST),lib/ditto/first/$(c)@../../../bin/$(c))
# Directories under rootfs/ that the image does not make otherwise, and
# Ditto's own license where `notices` finds it.
ROOTFS_DIRS := lib/ lib/ditto/ usr/ usr/share/ usr/share/doc/ usr/share/doc/ditto/ \
	usr/share/doc/ditto/LICENSE=LICENSE $(DITTO_DIRS)

# The console font: GNU Unifont's Latin, symbols and Hangul (fonts/README.md),
# loaded by the kernel from the root file system (kernel/drivers/fbcon.c).
FONT := $(BUILD)/ditto-16.font
FONT_SRC := $(sort $(wildcard fonts/*.hex))
$(FONT): $(FONT_SRC) $(TOOLS_DIR)/mkfont
	$(call msg,FONT,$@)
	$(Q)mkdir -p $(dir $@) && $(TOOLS_DIR)/mkfont $@ $(FONT_SRC) >/dev/null
FONT_CPIO := usr/ usr/share/ usr/share/fonts/ usr/share/fonts/ditto-16.font=$(FONT) \
	usr/share/fonts/README.md=fonts/README.md usr/share/fonts/COPYING.GPL-2=fonts/COPYING.GPL-2

CA_CPIO := etc/ssl/ etc/ssl/certs/ etc/ssl/certs/ca-certificates.crt=$(CA_BUNDLE) etc/ssl/certs/README.md=certs/README.md

# The test initramfs: utest as PID 1 and every test program under /test.
# BusyBox lives apart, in /opt/busybox/bin, so /bin holds Ditto's own.
$(BUILD)/test-initramfs.cpio: $(WIN_BINS) $(IMAGE_EXES) $(WINRUN) $(USER_TESTS) $(USER_SBIN) $(DFS_SBIN) $(DSH) $(DCMD) $(DRR) $(DAS) $(DLD) $(DLINK) $(HAN_FILES) $(HAN_TESTS) $(TC_TESTS) $(SH_TESTS) $(ROOTFS_FILES) LICENSE $(CA_BUNDLE) $(BUSYBOX) $(FONT) fonts/README.md fonts/COPYING.GPL-2 $(TOOLS_DIR)/mkcpio
	$(call msg,CPIO,$@)
	$(Q)$(TOOLS_DIR)/mkcpio $@ sbin/ test/ test/sh/ tmp/ bin/ etc/ mnt/ $(FONT_CPIO) $(CA_CPIO) \
	    $(ROOTFS_DIRS) $(foreach f,$(ROOTFS_FILES),$(patsubst rootfs/%,%,$(f))=$(f)) \
	    sbin/init=$(BUILD)/user/sbin/utest bin/dsh=$(DSH) bin/sh@dsh \
	    $(foreach t,$(DFS_TOOLS),sbin/$(t)=$(BUILD)/user/sbin/$(t)) \
	    bin/ditto-cmd=$(DCMD) $(foreach c,$(DCMD_NAMES),'bin/$(c)@ditto-cmd') bin/ditto-rr=$(DRR) \
	    bin/das=$(DAS) bin/dld=$(DLD) bin/ditto-link=$(DLINK) $(WIN_CPIO) bin/winrun=$(WINRUN) $(foreach t,$(USER_TESTS),test/$(notdir $(t))=$(t)) \
	    $(foreach t,$(SH_TESTS),test/sh/$(notdir $(t))=$(t)) \
	    test/tc/ $(foreach t,$(TC_TESTS),test/tc/$(notdir $(t))=$(t)) $(MUSL_CPIO) $(HAN_CPIO) $(HAN_TEST_CPIO) \
	    $(if $(BUSYBOX),opt/ opt/busybox/ opt/busybox/bin/ opt/busybox/bin/busybox=$(BUSYBOX) \
	        $(foreach a,$(BUSYBOX_APPLETS),'opt/busybox/bin/$(a)@busybox'))

# The Ditto image: init, the shell, Ditto's commands and /etc.  This is
# what `make run` boots, and nothing in it comes from anywhere else.
$(DITTO_CPIO): $(WIN_BINS) $(IMAGE_EXES) $(WINRUN) $(WINRUN_LINUX) $(BUILD)/user/sbin/init $(BUILD)/user/sbin/sudo $(BUILD)/user/sbin/ditto $(DFS_SBIN) $(DSH) $(DCMD) $(DRR) $(DAS) $(DLD) $(DLINK) $(HAN_FILES) $(ROOTFS_FILES) LICENSE $(CA_BUNDLE) $(FONT) fonts/README.md fonts/COPYING.GPL-2 $(TOOLS_DIR)/mkcpio
	$(call msg,CPIO,$@)
	$(Q)$(TOOLS_DIR)/mkcpio $@ sbin/ bin/ etc/ root/ tmp/ mnt/ $(FONT_CPIO) $(CA_CPIO) \
	    $(ROOTFS_DIRS) $(foreach f,$(ROOTFS_FILES),$(patsubst rootfs/%,%,$(f))=$(f)) \
	    sbin/init=$(BUILD)/user/sbin/init bin/sudo=$(BUILD)/user/sbin/sudo bin/ditto=$(BUILD)/user/sbin/ditto bin/dsh=$(DSH) bin/sh@dsh \
	    $(foreach t,$(DFS_TOOLS),sbin/$(t)=$(BUILD)/user/sbin/$(t)) \
	    bin/ditto-cmd=$(DCMD) $(foreach c,$(DCMD_NAMES),'bin/$(c)@ditto-cmd') bin/ditto-rr=$(DRR) \
	    bin/das=$(DAS) bin/dld=$(DLD) bin/ditto-link=$(DLINK) $(WIN_CPIO) bin/winrun=$(WINRUN) $(MUSL_CPIO) $(HAN_CPIO) \
	    lib/ditto/winrun-linux=$(WINRUN_LINUX)

image: $(DITTO_CPIO)

# CPUs the virtual machine gets: `make test CPUS=4`.  The tools that start
# their own machine (tools/vm.c) read the same number from DITTO_CPUS.
CPUS ?= $(or $(DITTO_CPUS),1)
export DITTO_CPUS := $(CPUS)
# CPU=EPYC-Genoa (Zen 4), CPU=max...: run on that CPU model.  QEMU's default
# has no XSAVE, so a modern CPU's paths are only tried this way.
QEMU_FLAGS ?= -m 512M -smp $(CPUS) $(if $(CPU),-cpu $(CPU)) -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04

# Boot Ditto with the screen and the serial line both showing the console.
# A virtio-net card on QEMU's user network; the host's 127.0.0.1:8080 is
# forwarded to Ditto's port 8080.  RUN_NET= boots without a card.
RUN_NET ?= -netdev user,id=n0,hostfwd=tcp:127.0.0.1:8080-:8080 -device virtio-net-pci,netdev=n0
# An AC'97 sound card on QEMU's default audio output (docs/sound.md).
# RUN_SOUND= boots without one.
RUN_SOUND ?= -device AC97
# A USB tablet, so the pointer moves in and out of QEMU's window without
# grabbing (docs/usb.md).  RUN_INPUT= leaves only the PS/2 mouse.
RUN_INPUT ?= -device qemu-xhci,id=xhci -device usb-tablet,bus=xhci.0

run: kernel $(DITTO_CPIO)
	$(QEMU) $(QEMU_FLAGS) -kernel $(BUILD)/ditto.bin -initrd $(DITTO_CPIO) -serial stdio $(RUN_NET) $(RUN_SOUND) $(RUN_INPUT)

# Boot Ditto in this terminal only (the console on the serial line).
run-serial: kernel $(DITTO_CPIO)
	$(QEMU) $(QEMU_FLAGS) -kernel $(BUILD)/ditto.bin -initrd $(DITTO_CPIO) -append console=ttyS0 \
	    -serial stdio -display none $(RUN_NET)

# Boot the real image, type commands into its console and check the
# answers, ending with poweroff.  See tools/boottest.c.
check-boot: kernel $(DITTO_CPIO) $(TOOLS_DIR)/boottest
	@QEMU="$(QEMU)" QEMU_FLAGS="$(QEMU_FLAGS)" $(TOOLS_DIR)/boottest $(BUILD)/ditto.bin $(DITTO_CPIO)

# Sound: boot with an AC'97 card, then HD Audio, recording to a WAV file, run
# /test/sound, and measure the tones it played.  See tools/soundtest.c.
check-sound: kernel $(BUILD)/test-initramfs.cpio $(TOOLS_DIR)/soundtest
	@QEMU="$(QEMU)" QEMU_FLAGS="$(QEMU_FLAGS)" timeout 900 $(TOOLS_DIR)/soundtest $(BUILD)/ditto.bin \
	    $(BUILD)/test-initramfs.cpio

# Game controllers: two USB pads (HID and Xbox 360) that the host plays
# through QEMU's usb-redir (tools/gameiotest.c), read by /test/gamepad
# through evdev and joydev, and by Windows programs through XInput and
# DirectInput; then Windows programs in a window read the keyboard and the
# mouse (DirectInput, raw input, the pointer) typed through the monitor.
check-gameio: kernel $(BUILD)/test-initramfs.cpio $(DITTO_CPIO) $(TOOLS_DIR)/gameiotest
	@QEMU="$(QEMU)" QEMU_FLAGS="$(QEMU_FLAGS)" timeout 900 $(TOOLS_DIR)/gameiotest $(BUILD)/ditto.bin \
	    $(BUILD)/test-initramfs.cpio $(DITTO_CPIO)

# Type on the screen console through the QEMU monitor and read the screen
# back by matching each cell against the font (Hangul input end to end).
check-screen: kernel $(DITTO_CPIO) $(TOOLS_DIR)/screentest
	@timeout 300 $(TOOLS_DIR)/screentest $(BUILD)/ditto.bin $(DITTO_CPIO) $(FONT_SRC)

# The screen on a virtio GPU with no VGA (drivers/virtio_gpu.c).
check-virtio-gpu: kernel $(DITTO_CPIO) $(TOOLS_DIR)/vgputest
	@timeout 300 $(TOOLS_DIR)/vgputest $(BUILD)/ditto.bin $(DITTO_CPIO) $(FONT_SRC)

# /dev/dri/card0 (kernel/drivers/drm.c) worked by kmstest, on standard VGA and on virtio-gpu.
check-drm: kernel $(DITTO_CPIO) $(TOOLS_DIR)/drmtest
	@timeout 600 $(TOOLS_DIR)/drmtest $(BUILD)/ditto.bin $(DITTO_CPIO) $(FONT_SRC)

# Windows programs on Ditto: user/w64/test/pecheck.exe, built here with
# clang and lld-link for Windows (no Windows SDK or C library needed), and
# the Windows build of ripgrep when the build machine has one (RG_EXE).
# See tools/petest.c.  Without clang and lld-link the test is skipped.
PE_CC      ?= clang
PE_LINK    ?= lld-link
PE_DLLTOOL ?= llvm-dlltool
PE_DIR     := $(BUILD)/pe
PE_CHECK   := $(PE_DIR)/pecheck.exe
PE_LIBS    := $(patsubst user/w64/test/%.def,$(PE_DIR)/%.lib,$(wildcard user/w64/test/*.def))
RG_EXE     ?= $(firstword $(wildcard /opt/*/lib/node_modules/@anthropic-ai/claude-code/vendor/ripgrep/x64-win32/rg.exe))
# more unmodified Windows programs for check-pe, if the build machine has
# them (launchers that come with common Node packages and with setuptools,
# pip and distlib; none is shipped here)
PE_FIND     = $(firstword $(wildcard $(1)))
HOST_EXES  ?= \
	clipboard=$(call PE_FIND,/opt/*/node_modules/clipboardy/fallbacks/windows/clipboard_x86_64.exe /usr/lib/node_modules/clipboardy/fallbacks/windows/clipboard_x86_64.exe) \
	fastlist=$(call PE_FIND,/opt/*/node_modules/pnpm/dist/vendor/fastlist-*-x64.exe /usr/lib/node_modules/pnpm/dist/vendor/fastlist-*-x64.exe) \
	cli=$(call PE_FIND,/usr/lib/*/site-packages/setuptools/cli-64.exe /usr/lib/*/dist-packages/setuptools/cli-64.exe /opt/*/platform/*/lib/*/site-packages/setuptools/cli-64.exe) \
	t64=$(call PE_FIND,/usr/lib/*/dist-packages/pip/_vendor/distlib/t64.exe /root/.local/share/uv/tools/*/lib/*/site-packages/distlib/t64.exe /opt/*/platform/*/lib/*/site-packages/pip/_vendor/distlib/t64.exe) \
	w64=$(call PE_FIND,/usr/lib/*/dist-packages/pip/_vendor/distlib/w64.exe /root/.local/share/uv/tools/*/lib/*/site-packages/distlib/w64.exe /opt/*/platform/*/lib/*/site-packages/pip/_vendor/distlib/w64.exe)

$(PE_DIR)/%.lib: user/w64/test/%.def
	@mkdir -p $(dir $@)
	$(call msg,DLLTOOL,$@)
	$(Q)$(PE_DLLTOOL) -m i386:x86-64 -d $< -l $@

$(PE_DIR)/pecheck.obj: user/w64/test/pecheck.c user/w64/test/win.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=x86_64-pc-windows-msvc -O2 -fms-extensions -ffreestanding -fno-stack-protector \
	    -fno-builtin -mno-stack-arg-probe -Wall -Wextra -Wno-missing-field-initializers $(WERROR) -c $< -o $@

# cxxcheck.exe: C++ exceptions and RTTI, compiled for the MSVC ABI
PE_CXX      ?= clang++
PE_CXXCHECK := $(PE_DIR)/cxxcheck.exe
$(PE_DIR)/cxxcheck.obj: user/w64/test/cxxcheck.cpp
	@mkdir -p $(dir $@)
	$(call msg,PECXX,$<)
	$(Q)$(PE_CXX) --target=x86_64-pc-windows-msvc -std=c++17 -O2 -fexceptions -fcxx-exceptions \
	    -fno-stack-protector -Wall $(WERROR) -c $< -o $@
$(PE_CXXCHECK): $(PE_DIR)/cxxcheck.obj $(PE_DIR)/msvcrt.lib $(PE_DIR)/vcruntime140.lib $(PE_DIR)/kernel32.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ $^

# the same program with its exception tables rewritten to FH4, the form
# Visual C++ 2019 and later write (clang writes only FH3)
PE_CXXCHECK4 := $(PE_DIR)/cxxcheck4.exe
$(PE_CXXCHECK4): $(PE_CXXCHECK) $(TOOLS_DIR)/fh4conv
	$(call msg,FH4,$@)
	$(Q)$(TOOLS_DIR)/fh4conv $< $@ >/dev/null

# dlltest.exe and the DLLs it brings (user/w64/test/dll): a program
# whose DLLs are loaded from its own folder
PE_DLLDIR   := $(PE_DIR)/dll
PE_DLLTEST  := $(PE_DLLDIR)/dlltest.exe
PE_DLLCFLAGS = --target=x86_64-pc-windows-msvc -O2 -fms-extensions -ffreestanding -fno-stack-protector \
	    -fno-builtin -mno-stack-arg-probe -Wall -Wextra -Wno-missing-field-initializers -Wno-unused-parameter $(WERROR)
$(PE_DLLDIR)/%.obj: user/w64/test/dll/%.c user/w64/test/dll/common.h user/w64/test/win.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) $(PE_DLLCFLAGS) -c $< -o $@
# dllb.dll first: dlla.dll imports it
$(PE_DLLDIR)/dllb.dll: $(PE_DLLDIR)/dllb.obj $(PE_DIR)/kernel32.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /dll /entry:DllMain /nodefaultlib /out:$@ /implib:$(PE_DLLDIR)/dllb.lib $^
$(PE_DLLDIR)/dlla.dll: $(PE_DLLDIR)/dlla.obj user/w64/test/dll/dlla.def $(PE_DLLDIR)/dllb.dll $(PE_DIR)/kernel32.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /dll /entry:DllMain /nodefaultlib /def:user/w64/test/dll/dlla.def /out:$@ \
	    /implib:$(PE_DLLDIR)/dlla.lib $(PE_DLLDIR)/dlla.obj $(PE_DLLDIR)/dllb.lib $(PE_DIR)/kernel32.lib
$(PE_DLLDIR)/dllc.dll: $(PE_DLLDIR)/dllc.obj user/w64/test/dll/dllc.def $(PE_DIR)/kernel32.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /dll /entry:DllMain /nodefaultlib /def:user/w64/test/dll/dllc.def /out:$@ \
	    /implib:$(PE_DLLDIR)/dllc.lib $(PE_DLLDIR)/dllc.obj $(PE_DIR)/kernel32.lib
$(PE_DLLTEST): $(PE_DLLDIR)/dlltest.obj $(PE_DLLDIR)/dlla.dll $(PE_DLLDIR)/dllb.dll $(PE_DLLDIR)/dllc.dll \
	    $(PE_DIR)/kernel32.lib $(PE_DIR)/ntdll.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:console /nodefaultlib /delayload:dllb.dll /out:$@ \
	    $(PE_DLLDIR)/dlltest.obj $(PE_DLLDIR)/dlla.lib $(PE_DLLDIR)/dllb.lib $(PE_DIR)/kernel32.lib $(PE_DIR)/ntdll.lib

# guicheck.exe: windows, messages, input and drawing (user32, gdi32)
PE_GUICHECK := $(PE_DIR)/guicheck.exe
$(PE_DIR)/guicheck.obj: user/w64/test/guicheck.c user/w64/test/win.h user/w64/test/wingui.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=x86_64-pc-windows-msvc -O2 -fms-extensions -ffreestanding -fno-stack-protector \
	    -fno-builtin -mno-stack-arg-probe -Wall -Wextra -Wno-missing-field-initializers $(WERROR) -c $< -o $@
$(PE_GUICHECK): $(PE_DIR)/guicheck.obj $(PE_DIR)/kernel32.lib $(PE_DIR)/user32.lib $(PE_DIR)/gdi32.lib $(PE_DIR)/gdiplus.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:windows /nodefaultlib /out:$@ $^

# glcheck.exe: OpenGL (opengl32, glu32) drawn and read back, against
# msvcrt.dll with the headers in user/w64/test/inc (GL/*.h: tools/glheaders.c)
PE_GLCHECK := $(PE_DIR)/glcheck.exe
$(PE_DIR)/glcheck.obj: user/w64/test/glcheck.c $(wildcard user/w64/test/inc/*.h user/w64/test/inc/GL/*.h) \
	    user/w64/test/win.h user/w64/test/wingui.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=x86_64-pc-windows-msvc -O2 -fno-stack-protector -mno-stack-arg-probe -fno-ms-compatibility \
	    -Iuser/w64/test/inc -Iuser/w64/test -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
	    -Wno-missing-field-initializers $(WERROR) -c $< -o $@
$(PE_GLCHECK): $(PE_DIR)/glcheck.obj $(PE_DIR)/msvcrt.lib $(PE_DIR)/kernel32.lib $(PE_DIR)/user32.lib \
	    $(PE_DIR)/gdi32.lib $(PE_DIR)/opengl32.lib $(PE_DIR)/glu32.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:windows /nodefaultlib /out:$@ $^

# vkcheck.exe: Vulkan through vulkan-1.dll (user/w64/vulkan.c) into a
# window, with Khronos' headers in user/w64/inc (tools/vktest.c runs it)
PE_VKCHECK := $(PE_DIR)/vkcheck.exe
$(PE_DIR)/vkcheck.obj: user/w64/test/vkcheck.c $(wildcard user/w64/test/inc/*.h user/w64/inc/vulkan/*.h) \
	    user/w64/test/win.h user/w64/test/wingui.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=x86_64-pc-windows-msvc -O2 -fno-stack-protector -mno-stack-arg-probe -fno-ms-compatibility \
	    -Iuser/w64/test/inc -Iuser/w64/test -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
	    -Wno-missing-field-initializers $(WERROR) -c $< -o $@
$(PE_VKCHECK): $(PE_DIR)/vkcheck.obj $(PE_DIR)/msvcrt.lib $(PE_DIR)/kernel32.lib $(PE_DIR)/user32.lib $(PE_DIR)/vulkan-1.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:windows /nodefaultlib /out:$@ $^

# vkload.exe: loads vulkan-1.dll itself (LoadLibrary), with no import of it
PE_VKLOAD := $(PE_DIR)/vkload.exe
$(PE_DIR)/vkload.obj: user/w64/test/vkload.c $(wildcard user/w64/test/inc/*.h user/w64/inc/vulkan/*.h) user/w64/test/win.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=x86_64-pc-windows-msvc -O2 -fno-stack-protector -mno-stack-arg-probe -fno-ms-compatibility \
	    -Iuser/w64/test/inc -Iuser/w64/test -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
	    -Wno-missing-field-initializers $(WERROR) -c $< -o $@
$(PE_VKLOAD): $(PE_DIR)/vkload.obj $(PE_DIR)/msvcrt.lib $(PE_DIR)/kernel32.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:console /nodefaultlib /out:$@ $^

# vkcheck32.exe: the same program built for 32-bit Windows, through the
# 32-bit vulkan-1.dll (user/w64/vulkan32.c, pe32.c's call layer); its
# import library comes from the .def tools/vkgen32.c writes
PE_VKCHECK32 := $(PE_DIR)/pe32/vkcheck32.exe
$(PE_DIR)/pe32/vulkan-1.lib: $(VK32_DEF)
	@mkdir -p $(dir $@)
	$(call msg,DLLTOOL,$@)
	$(Q)$(PE_DLLTOOL) -m i386 -k -d $< -l $@
$(PE_DIR)/pe32/vk%.lib: user/w64/test/pe32/vk%.def
	@mkdir -p $(dir $@)
	$(call msg,DLLTOOL,$@)
	$(Q)$(PE_DLLTOOL) -m i386 -k -d $< -l $@
$(PE_DIR)/pe32/vkcheck32.obj: user/w64/test/vkcheck.c $(wildcard user/w64/test/inc/*.h user/w64/inc/vulkan/*.h) user/w64/test/crt32.h \
	    user/w64/test/win.h user/w64/test/wingui.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=i686-pc-windows-msvc -O2 -fno-stack-protector -mno-stack-arg-probe -fno-ms-compatibility \
	    -Iuser/w64/test/inc -Iuser/w64/test -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
	    -Wno-missing-field-initializers $(WERROR) -c $< -o $@
$(PE_VKCHECK32): $(PE_DIR)/pe32/vkcheck32.obj $(PE_DIR)/pe32/vkcrt.lib $(PE_DIR)/pe32/vkk32.lib $(PE_DIR)/pe32/vku32.lib \
	    $(PE_DIR)/pe32/vulkan-1.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:windows /nodefaultlib /out:$@ $^

# d3dcheck32.exe: the same for 32-bit Windows, with DXVK's x32 DLLs (check-dxvk)
PE_D3DCHECK32 := $(PE_DIR)/pe32/d3dcheck32.exe
$(PE_DIR)/pe32/d3dcheck32.obj: user/w64/test/d3dcheck.c $(wildcard user/w64/test/inc/*.h) user/w64/test/win.h user/w64/test/wingui.h \
	    user/w64/test/crt32.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=i686-pc-windows-msvc -O2 -fno-stack-protector -mno-stack-arg-probe -fno-ms-compatibility \
	    -Iuser/w64/test/inc -Iuser/w64/test -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
	    -Wno-missing-field-initializers $(WERROR) -c $< -o $@
$(PE_D3DCHECK32): $(PE_DIR)/pe32/d3dcheck32.obj $(PE_DIR)/pe32/vkcrt.lib $(PE_DIR)/pe32/vkk32.lib $(PE_DIR)/pe32/vku32.lib \
	    $(PE_DIR)/pe32/vkd3d11.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:windows /nodefaultlib /out:$@ $^

# d3dcheck.exe: Direct3D 11 through DXVK's d3d11.dll and dxgi.dll (put
# beside it) on vulkan-1.dll (tools/vktest.c runs it for check-dxvk)
PE_D3DCHECK := $(PE_DIR)/d3dcheck.exe
$(PE_DIR)/d3dcheck.obj: user/w64/test/d3dcheck.c $(wildcard user/w64/test/inc/*.h) user/w64/test/win.h user/w64/test/wingui.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=x86_64-pc-windows-msvc -O2 -fno-stack-protector -mno-stack-arg-probe -fno-ms-compatibility \
	    -Iuser/w64/test/inc -Iuser/w64/test -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
	    -Wno-missing-field-initializers $(WERROR) -c $< -o $@
$(PE_D3DCHECK): $(PE_DIR)/d3dcheck.obj $(PE_DIR)/msvcrt.lib $(PE_DIR)/kernel32.lib $(PE_DIR)/user32.lib $(PE_DIR)/d3d11.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:windows /nodefaultlib /out:$@ $^

# d3d9check.exe and d3d9check32.exe: Direct3D 9 (fixed function: a triangle,
# a textured quad) through DXVK's d3d9.dll, for x64 and 32-bit Windows (check-dxvk)
PE_D3D9CHECK := $(PE_DIR)/d3d9check.exe
PE_D3D9CHECK32 := $(PE_DIR)/pe32/d3d9check32.exe
$(PE_DIR)/d3d9check.obj: user/w64/test/d3d9check.c $(wildcard user/w64/test/inc/*.h) user/w64/test/win.h user/w64/test/wingui.h \
	    user/w64/test/crt32.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=x86_64-pc-windows-msvc -O2 -fno-stack-protector -mno-stack-arg-probe -fno-ms-compatibility \
	    -Iuser/w64/test/inc -Iuser/w64/test -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
	    -Wno-missing-field-initializers $(WERROR) -c $< -o $@
$(PE_D3D9CHECK): $(PE_DIR)/d3d9check.obj $(PE_DIR)/msvcrt.lib $(PE_DIR)/kernel32.lib $(PE_DIR)/user32.lib $(PE_DIR)/d3d9.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:windows /nodefaultlib /out:$@ $^
$(PE_DIR)/pe32/d3d9check32.obj: user/w64/test/d3d9check.c $(wildcard user/w64/test/inc/*.h) user/w64/test/win.h \
	    user/w64/test/wingui.h user/w64/test/crt32.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=i686-pc-windows-msvc -O2 -fno-stack-protector -mno-stack-arg-probe -fno-ms-compatibility \
	    -Iuser/w64/test/inc -Iuser/w64/test -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
	    -Wno-missing-field-initializers $(WERROR) -c $< -o $@
$(PE_D3D9CHECK32): $(PE_DIR)/pe32/d3d9check32.obj $(PE_DIR)/pe32/vkcrt.lib $(PE_DIR)/pe32/vkk32.lib \
	    $(PE_DIR)/pe32/vku32.lib $(PE_DIR)/pe32/vkd3d9.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:windows /nodefaultlib /out:$@ $^

# netcheck.exe: Windows Sockets on the loopback, winmm timers and wave
# output, console input records (user/w64/test/netcheck.c)
PE_NETCHECK := $(PE_DIR)/netcheck.exe
$(PE_DIR)/netcheck.obj: user/w64/test/netcheck.c $(wildcard user/w64/test/inc/*.h) user/w64/test/win.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=x86_64-pc-windows-msvc -O2 -fno-stack-protector -mno-stack-arg-probe -fno-ms-compatibility \
	    -fms-extensions -Iuser/w64/test/inc -Iuser/w64/test -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
	    -Wno-missing-field-initializers $(WERROR) -c $< -o $@
$(PE_NETCHECK): $(PE_DIR)/netcheck.obj $(PE_DIR)/msvcrt.lib $(PE_DIR)/kernel32.lib $(PE_DIR)/ws2_32.lib $(PE_DIR)/winhttp.lib \
	    $(PE_DIR)/winmm.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:console /nodefaultlib /out:$@ $^

# xproccheck.exe: Windows objects shared between processes: inheritance,
# names, DuplicateHandle across processes, named pipes (user/w64/test/xproccheck.c)
PE_XPROCCHECK := $(PE_DIR)/xproccheck.exe
$(PE_DIR)/xproccheck.obj: user/w64/test/xproccheck.c $(wildcard user/w64/test/inc/*.h) user/w64/test/win.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=x86_64-pc-windows-msvc -O2 -fno-stack-protector -mno-stack-arg-probe -fno-ms-compatibility \
	    -fms-extensions -Iuser/w64/test/inc -Iuser/w64/test -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
	    -Wno-missing-field-initializers $(WERROR) -c $< -o $@
$(PE_XPROCCHECK): $(PE_DIR)/xproccheck.obj $(PE_DIR)/msvcrt.lib $(PE_DIR)/kernel32.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:console /nodefaultlib /out:$@ $^

# wavecheck.exe: tones through winmm's waveOut, which check-sound hears
# (user/w64/test/wavecheck.c)
PE_WAVECHECK := $(PE_DIR)/wavecheck.exe
$(PE_DIR)/wavecheck.obj: user/w64/test/wavecheck.c $(wildcard user/w64/test/inc/*.h) user/w64/test/win.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=x86_64-pc-windows-msvc -O2 -fno-stack-protector -mno-stack-arg-probe -fno-ms-compatibility \
	    -fms-extensions -Iuser/w64/test/inc -Iuser/w64/test -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
	    -Wno-missing-field-initializers $(WERROR) -c $< -o $@
$(PE_WAVECHECK): $(PE_DIR)/wavecheck.obj $(PE_DIR)/msvcrt.lib $(PE_DIR)/kernel32.lib $(PE_DIR)/winmm.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:console /nodefaultlib /out:$@ $^

# gamesnd.exe and gamesnd32.exe: a tone through each sound API games use
# (waveOut, DirectSound, XAudio2 2.9 and 2.7, WASAPI), for x64 and 32-bit
# Windows, which check-sound hears (user/w64/test/gamesnd.c)
PE_GAMESND := $(PE_DIR)/gamesnd.exe
PE_GAMESND32 := $(PE_DIR)/pe32/gamesnd32.exe
$(PE_DIR)/gamesnd.obj: user/w64/test/gamesnd.c $(wildcard user/w64/test/inc/*.h) user/w64/test/win.h user/w64/test/crt32.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=x86_64-pc-windows-msvc -O2 -fno-stack-protector -mno-stack-arg-probe -fno-ms-compatibility \
	    -fms-extensions -Iuser/w64/test/inc -Iuser/w64/test -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
	    -Wno-missing-field-initializers $(WERROR) -c $< -o $@
$(PE_GAMESND): $(PE_DIR)/gamesnd.obj $(PE_DIR)/msvcrt.lib $(PE_DIR)/kernel32.lib $(PE_DIR)/winmm.lib $(PE_DIR)/dsound.lib \
	    $(PE_DIR)/xaudio2_9.lib $(PE_DIR)/ole32.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:console /nodefaultlib /out:$@ $^
$(PE_DIR)/pe32/gs%.lib: user/w64/test/pe32/gs%.def
	@mkdir -p $(dir $@)
	$(call msg,DLLTOOL,$@)
	$(Q)$(PE_DLLTOOL) -m i386 -k -d $< -l $@
$(PE_DIR)/pe32/gamesnd32.obj: user/w64/test/gamesnd.c $(wildcard user/w64/test/inc/*.h) user/w64/test/win.h user/w64/test/crt32.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=i686-pc-windows-msvc -O2 -fno-stack-protector -mno-stack-arg-probe -fno-ms-compatibility \
	    -fms-extensions -Iuser/w64/test/inc -Iuser/w64/test -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
	    -Wno-missing-field-initializers $(WERROR) -c $< -o $@
$(PE_GAMESND32): $(PE_DIR)/pe32/gamesnd32.obj $(PE_DIR)/pe32/vkcrt.lib $(PE_DIR)/pe32/gsk32.lib $(PE_DIR)/pe32/gsmm.lib \
	    $(PE_DIR)/pe32/gsds.lib $(PE_DIR)/pe32/gsxa.lib $(PE_DIR)/pe32/gsole.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:console /nodefaultlib /out:$@ $^

# padcheck.exe and padcheck32.exe: the pads through XInput and
# DirectInput 8, for x64 and 32-bit Windows, which check-gameio drives
# (user/w64/test/padcheck.c)
PE_PADCHECK := $(PE_DIR)/padcheck.exe
PE_PADCHECK32 := $(PE_DIR)/pe32/padcheck32.exe
$(PE_DIR)/padcheck.obj: user/w64/test/padcheck.c $(wildcard user/w64/test/inc/*.h) user/w64/test/win.h user/w64/test/crt32.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=x86_64-pc-windows-msvc -O2 -fno-stack-protector -mno-stack-arg-probe -fno-ms-compatibility \
	    -fms-extensions -Iuser/w64/test/inc -Iuser/w64/test -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
	    -Wno-missing-field-initializers $(WERROR) -c $< -o $@
$(PE_PADCHECK): $(PE_DIR)/padcheck.obj $(PE_DIR)/msvcrt.lib $(PE_DIR)/kernel32.lib $(PE_DIR)/xinput1_4.lib $(PE_DIR)/dinput8.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:console /nodefaultlib /out:$@ $^
$(PE_DIR)/pe32/padcheck32.obj: user/w64/test/padcheck.c $(wildcard user/w64/test/inc/*.h) user/w64/test/win.h user/w64/test/crt32.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=i686-pc-windows-msvc -O2 -fno-stack-protector -mno-stack-arg-probe -fno-ms-compatibility \
	    -fms-extensions -Iuser/w64/test/inc -Iuser/w64/test -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
	    -Wno-missing-field-initializers $(WERROR) -c $< -o $@
$(PE_PADCHECK32): $(PE_DIR)/pe32/padcheck32.obj $(PE_DIR)/pe32/vkcrt.lib $(PE_DIR)/pe32/gsk32.lib $(PE_DIR)/pe32/gsxi.lib \
	    $(PE_DIR)/pe32/gsdi.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:console /nodefaultlib /out:$@ $^

# kbcheck.exe and kbcheck32.exe: the keyboard and mouse through
# DirectInput 8 and raw input in a window, x64 and 32-bit (check-gameio)
# (user/w64/test/kbcheck.c)
PE_KBCHECK := $(PE_DIR)/kbcheck.exe
PE_KBCHECK32 := $(PE_DIR)/pe32/kbcheck32.exe
$(PE_DIR)/kbcheck.obj: user/w64/test/kbcheck.c $(wildcard user/w64/test/inc/*.h) user/w64/test/win.h user/w64/test/crt32.h user/w64/test/wingui.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=x86_64-pc-windows-msvc -O2 -fno-stack-protector -mno-stack-arg-probe -fno-ms-compatibility \
	    -fms-extensions -Iuser/w64/test/inc -Iuser/w64/test -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
	    -Wno-missing-field-initializers $(WERROR) -c $< -o $@
$(PE_KBCHECK): $(PE_DIR)/kbcheck.obj $(PE_DIR)/msvcrt.lib $(PE_DIR)/kernel32.lib $(PE_DIR)/user32.lib $(PE_DIR)/dinput8.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:console /nodefaultlib /out:$@ $^
$(PE_DIR)/pe32/kbcheck32.obj: user/w64/test/kbcheck.c $(wildcard user/w64/test/inc/*.h) user/w64/test/win.h user/w64/test/crt32.h user/w64/test/wingui.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=i686-pc-windows-msvc -O2 -fno-stack-protector -mno-stack-arg-probe -fno-ms-compatibility \
	    -fms-extensions -Iuser/w64/test/inc -Iuser/w64/test -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
	    -Wno-missing-field-initializers $(WERROR) -c $< -o $@
$(PE_KBCHECK32): $(PE_DIR)/pe32/kbcheck32.obj $(PE_DIR)/pe32/vkcrt.lib $(PE_DIR)/pe32/gsk32.lib $(PE_DIR)/pe32/gsu32.lib \
	    $(PE_DIR)/pe32/gsdi.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:console /nodefaultlib /out:$@ $^

# dcave.exe: the light cave game (user/3d) as a Windows program: the
# game's core compiled unchanged for Windows, with the user32/gdi32
# front end dcave_win.c, against msvcrt.dll (headers: user/w64/test/inc)
PE_DCAVE    := $(PE_DIR)/dcave.exe
PE_3D_SRCS  := user/3d/dcave_win.c user/3d/game.c user/3d/cave.c user/3d/art.c user/3d/r3d.c
PE_3D_OBJS  := $(patsubst user/3d/%.c,$(PE_DIR)/3d/%.obj,$(PE_3D_SRCS))
$(PE_DIR)/3d/%.obj: user/3d/%.c $(wildcard user/3d/*.h) $(wildcard user/w64/test/inc/*.h) user/w64/test/win.h user/w64/test/wingui.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=x86_64-pc-windows-msvc -O2 -fno-stack-protector -mno-stack-arg-probe -fno-ms-compatibility \
	    -Iuser/w64/test/inc -Iuser/w64/test -Iuser/3d -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
	    -Wno-missing-field-initializers $(WERROR) -c $< -o $@
$(PE_DCAVE): $(PE_3D_OBJS) $(PE_DIR)/msvcrt.lib $(PE_DIR)/kernel32.lib $(PE_DIR)/user32.lib $(PE_DIR)/gdi32.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:windows /nodefaultlib /out:$@ $^

# dcave_gl.exe: the same game drawn with OpenGL 1.1 (opengl32, glu32)
PE_DCAVE_GL := $(PE_DIR)/dcave_gl.exe
PE_3DGL_OBJS := $(patsubst user/3d/%.c,$(PE_DIR)/3d/%.obj,user/3d/dcave_gl.c user/3d/game.c user/3d/cave.c user/3d/art.c \
	    user/3d/r3d.c)
$(PE_DIR)/3d/dcave_gl.obj: $(wildcard user/w64/test/inc/GL/*.h)
$(PE_DCAVE_GL): $(PE_3DGL_OBJS) $(PE_DIR)/msvcrt.lib $(PE_DIR)/kernel32.lib $(PE_DIR)/user32.lib $(PE_DIR)/gdi32.lib \
	    $(PE_DIR)/opengl32.lib $(PE_DIR)/glu32.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:windows /nodefaultlib /out:$@ $^

# glcheck32.exe and dcave_gl32.exe: the same two programs built for 32-bit
# Windows, through the 32-bit opengl32.dll and glu32.dll (user/w64/gl32.c,
# pe32.c's call layer).  The import lists of opengl32 and glu32 come from
# tools/glheaders.c; check-pe32 runs glcheck32, check-3d dcave_gl32.  glcheck32 does
# its arithmetic in SSE, as the x64 build does, so that its pictures are the
# x64 one's to the bit; dcave_gl32 keeps the x87 of old games.
PE_GLCHECK32  := $(PE_DIR)/pe32/glcheck32.exe
PE_DCAVE_GL32 := $(PE_DIR)/pe32/dcave_gl32.exe
PE_GL32_LIBS  := $(addprefix $(PE_DIR)/pe32/,opengl32.lib glu32.lib glcrt.lib glkern.lib gluser.lib glgdi.lib glnt.lib)
PE_3DGL32_OBJS := $(patsubst user/3d/%.c,$(PE_DIR)/pe32/3d/%.obj,user/3d/dcave_gl.c user/3d/game.c user/3d/cave.c \
	    user/3d/art.c user/3d/r3d.c)
$(PE_GL32_LIBS): $(PE_DIR)/pe32/%.lib: user/w64/test/pe32/%.def
	@mkdir -p $(dir $@)
	$(call msg,DLLTOOL,$@)
	$(Q)$(PE_DLLTOOL) -m i386 -k -d $< -l $@
$(PE_DIR)/pe32/glcheck32.obj: user/w64/test/glcheck.c $(wildcard user/w64/test/inc/*.h user/w64/test/inc/GL/*.h) \
	    user/w64/test/win.h user/w64/test/wingui.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=i686-pc-windows-msvc -O2 -msse2 -mfpmath=sse -fno-stack-protector -mno-stack-arg-probe -fno-ms-compatibility \
	    -Iuser/w64/test/inc -Iuser/w64/test -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
	    -Wno-missing-field-initializers $(WERROR) -c $< -o $@
$(PE_GLCHECK32): $(PE_DIR)/pe32/glcheck32.obj $(PE_GL32_LIBS)
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:windows /nodefaultlib /out:$@ $^
$(PE_DIR)/pe32/3d/%.obj: user/3d/%.c $(wildcard user/3d/*.h) $(wildcard user/w64/test/inc/*.h user/w64/test/inc/GL/*.h) \
	    user/w64/test/win.h user/w64/test/wingui.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=i686-pc-windows-msvc -O2 -fno-stack-protector -mno-stack-arg-probe -fno-ms-compatibility \
	    -Iuser/w64/test/inc -Iuser/w64/test -Iuser/3d -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
	    -Wno-missing-field-initializers $(WERROR) -c $< -o $@
$(PE_DCAVE_GL32): $(PE_3DGL32_OBJS) $(PE_GL32_LIBS)
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:windows /nodefaultlib /out:$@ $^

$(PE_CHECK): $(PE_DIR)/pecheck.obj $(PE_LIBS)
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:console /nodefaultlib /base:0x7e0000000000 /out:$@ $^

# t32api.exe: a 32-bit program (user/w64/test/pe32/t32api.c) that calls what installers
# use, through the 32-bit call layer (pe32.c); check-pe32 runs it in Ditto (tools/pe32test.c)
PE32_DIR    := $(PE_DIR)/pe32
PE_T32API   := $(PE32_DIR)/t32api.exe
$(PE32_DIR)/k32.lib: user/w64/test/pe32/k32.def
	@mkdir -p $(dir $@)
	$(call msg,DLLTOOL,$@)
	$(Q)$(PE_DLLTOOL) -m i386 -k -d $< -l $@
$(PE32_DIR)/t32api.obj: user/w64/test/pe32/t32api.c
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=i686-pc-windows-msvc -O1 -ffreestanding -fno-stack-protector -fno-builtin \
	    -mno-stack-arg-probe -Wall -Wno-unused-parameter $(WERROR) -c $< -o $@
$(PE_T32API): $(PE32_DIR)/t32api.obj $(PE32_DIR)/k32.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start@0 /subsystem:console /nodefaultlib /dynamicbase /out:$@ $^

# dlgcheck32.exe: a dialog from the program's own resources, built from
# user/w64/test/pe32/dlgcheck.rc with llvm-rc (its bitmap made by
# tools/mkbmp.c), painted and read back (user/w64/test/pe32/dlgcheck.c)
PE_RC       ?= llvm-rc
PE_DLGCHECK := $(PE32_DIR)/dlgcheck32.exe
$(PE32_DIR)/dlg%.lib: user/w64/test/pe32/dlg%.def
	@mkdir -p $(dir $@)
	$(call msg,DLLTOOL,$@)
	$(Q)$(PE_DLLTOOL) -m i386 -k -d $< -l $@
$(PE32_DIR)/dlgcheck.bmp: $(TOOLS_DIR)/mkbmp
	@mkdir -p $(dir $@)
	$(Q)$(TOOLS_DIR)/mkbmp $@ 16 8 ff0000 00ff00 0000ff ffff00
$(PE32_DIR)/dlgcheck.res: user/w64/test/pe32/dlgcheck.rc $(PE32_DIR)/dlgcheck.bmp
	$(call msg,RC,$<)
	$(Q)$(PE_RC) /nologo /I $(PE32_DIR) /fo $@ $<
$(PE32_DIR)/dlgcheck32.obj: user/w64/test/pe32/dlgcheck.c user/w64/test/win.h user/w64/test/wingui.h user/w64/test/crt32.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=i686-pc-windows-msvc -O2 -fno-stack-protector -mno-stack-arg-probe -fno-ms-compatibility \
	    -fms-extensions -Iuser/w64/test/inc -Iuser/w64/test -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
	    -Wno-missing-field-initializers $(WERROR) -c $< -o $@
$(PE_DLGCHECK): $(PE32_DIR)/dlgcheck32.obj $(PE32_DIR)/dlgcheck.res $(PE_DIR)/pe32/vkcrt.lib $(PE32_DIR)/dlgk32.lib \
	    $(PE32_DIR)/dlgu32.lib $(PE32_DIR)/dlggdi.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:windows /nodefaultlib /out:$@ $^

# rescheck.exe and rescheck32.exe: the program's own resources through
# kernel32's resource functions (EnumResource*, FindResourceEx, LoadString),
# and a crash for winrun's crash report, for x64 and 32-bit Windows, from
# user/w64/test/rescheck.c and res/rescheck.rc (check-pe, check-pe32)
PE_RESCHECK   := $(PE_DIR)/res/rescheck.exe
PE_RESCHECK32 := $(PE_DIR)/res/rescheck32.exe
RES_CFLAGS := -O2 -fno-stack-protector -mno-stack-arg-probe -fno-ms-compatibility -fms-extensions -Iuser/w64/test/inc \
	-Iuser/w64/test -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-missing-field-initializers $(WERROR)
$(PE_DIR)/res/%64.lib: user/w64/test/res/%64.def
	@mkdir -p $(dir $@)
	$(call msg,DLLTOOL,$@)
	$(Q)$(PE_DLLTOOL) -m i386:x86-64 -d $< -l $@
$(PE_DIR)/res/%32.lib: user/w64/test/res/%32.def
	@mkdir -p $(dir $@)
	$(call msg,DLLTOOL,$@)
	$(Q)$(PE_DLLTOOL) -m i386 -k -d $< -l $@
$(PE_DIR)/res/rescheck.res: user/w64/test/res/rescheck.rc
	@mkdir -p $(dir $@)
	$(call msg,RC,$<)
	$(Q)$(PE_RC) /nologo /fo $@ $<
$(PE_DIR)/res/rescheck.obj: user/w64/test/rescheck.c user/w64/test/win.h user/w64/test/crt32.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=x86_64-pc-windows-msvc $(RES_CFLAGS) -c $< -o $@
$(PE_DIR)/res/rescheck32.obj: user/w64/test/rescheck.c user/w64/test/win.h user/w64/test/crt32.h
	@mkdir -p $(dir $@)
	$(call msg,PECC,$<)
	$(Q)$(PE_CC) --target=i686-pc-windows-msvc $(RES_CFLAGS) -c $< -o $@
$(PE_RESCHECK): $(PE_DIR)/res/rescheck.obj $(PE_DIR)/res/rescheck.res $(PE_DIR)/msvcrt.lib $(PE_DIR)/res/kern64.lib \
	    $(PE_DIR)/res/user64.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:console /nodefaultlib /out:$@ $^
$(PE_RESCHECK32): $(PE_DIR)/res/rescheck32.obj $(PE_DIR)/res/rescheck.res $(PE_DIR)/pe32/vkcrt.lib \
	    $(PE_DIR)/res/kern32.lib $(PE_DIR)/res/user32.lib
	$(call msg,PELD,$@)
	$(Q)$(PE_LINK) /nologo /entry:start /subsystem:console /nodefaultlib /out:$@ $^

# NSIS_SETUP: an NSIS installer (made with the Modern UI, e.g. NSIS's own
# nsis-3.*-setup.exe) for check-pe32 to install silently and to page
# through; none is shipped, and without one that part is skipped
NSIS_SETUP ?=

check-pe32: kernel $(DITTO_CPIO) $(TOOLS_DIR)/pe32test
	@if command -v $(PE_CC) >/dev/null && command -v $(PE_LINK) >/dev/null && command -v $(PE_DLLTOOL) >/dev/null; then \
	    dlg=none; res=none; if command -v $(PE_RC) >/dev/null; then dlg=$(PE_DLGCHECK); res=$(PE_RESCHECK32); else echo "check-pe32: dlgcheck32.exe skipped (needs llvm-rc)"; fi; \
	    $(MAKE) --no-print-directory $(PE_T32API) $(PE_GLCHECK32) $(PE_GLCHECK) $$([ $$dlg = none ] || echo $$dlg $$res) && \
	    timeout 900 $(TOOLS_DIR)/pe32test $(BUILD)/ditto.bin $(DITTO_CPIO) $(PE_T32API) $(PE_GLCHECK32) $(PE_GLCHECK) \
	        dlgcheck=$$dlg rescheck=$$res nsis=$(if $(NSIS_SETUP),$(abspath $(NSIS_SETUP)),none); \
	else echo "check-pe32: skipped (needs clang, lld-link and llvm-dlltool)"; fi

check-pe: kernel $(DITTO_CPIO) $(TOOLS_DIR)/petest
	@if command -v $(PE_CC) >/dev/null && command -v $(PE_CXX) >/dev/null && command -v $(PE_LINK) >/dev/null && command -v $(PE_DLLTOOL) >/dev/null; then \
	    res=; if command -v $(PE_RC) >/dev/null; then res=$(PE_RESCHECK); else echo "check-pe: rescheck.exe skipped (needs llvm-rc)"; fi; \
	    $(MAKE) --no-print-directory $(PE_CHECK) $(PE_CXXCHECK) $(PE_CXXCHECK4) $(PE_DLLTEST) $(PE_GUICHECK) $(PE_GLCHECK) $(PE_NETCHECK) $(PE_XPROCCHECK) $$res && \
	    timeout 900 $(TOOLS_DIR)/petest $(BUILD)/ditto.bin $(DITTO_CPIO) $(PE_CHECK) $(if $(RG_EXE),$(RG_EXE),none) \
	        cxxcheck=$(PE_CXXCHECK) cxxcheck4=$(PE_CXXCHECK4) dlltest=$(PE_DLLTEST) guicheck=$(PE_GUICHECK) glcheck=$(PE_GLCHECK) netcheck=$(PE_NETCHECK) xproccheck=$(PE_XPROCCHECK) rescheck=$$res $(HOST_EXES); \
	else echo "check-pe: skipped (needs clang, lld-link and llvm-dlltool)"; fi

# Use the window system with the keyboard and the mouse through the QEMU
# monitor and check the screen dumps.  See tools/wintest.c.
# Mozilla's Firefox draws a page on Ditto (FIREFOX=firefox-*.tar.xz).
check-firefox: kernel $(DITTO_CPIO) $(TOOLS_DIR)/mkrootfs $(TOOLS_DIR)/firefoxtest
	@timeout 1800 $(TOOLS_DIR)/firefoxtest $(BUILD)/ditto.bin $(DITTO_CPIO) $(FIREFOX)

# A Wayland program in a Ditto window through dwl (tools/wltest.c).
check-wayland: kernel $(DITTO_CPIO) $(TOOLS_DIR)/mkrootfs $(TOOLS_DIR)/wltest
	@timeout 1500 $(TOOLS_DIR)/wltest $(BUILD)/ditto.bin $(DITTO_CPIO) $(FIREFOX)

# How fast Wayland programs, Firefox among them, reach the screen, and
# whether the pointer stays whole over them (tools/ffbench.c).  Builds the
# Ubuntu disk with Firefox first (FIREFOX=firefox-*.tar.xz); FFBENCH_DISK=
# an image built before skips that.  FFBENCH_ARGS: --secs N, --shots N,
# --no-firefox, --no-synthetic.
bench-firefox: kernel $(DITTO_CPIO) $(TOOLS_DIR)/mkrootfs $(TOOLS_DIR)/ffbench
	@img=$${FFBENCH_DISK:-$(BUILD)/ffbench.img}; \
	if [ -z "$$FFBENCH_DISK" ]; then $(TOOLS_DIR)/mkrootfs "$$img" 2560 --with-x --firefox=$(abspath $(FIREFOX)) > /dev/null || exit 1; fi; \
	timeout 3600 $(TOOLS_DIR)/ffbench $(BUILD)/ditto.bin $(DITTO_CPIO) "$$img" $(FFBENCH_ARGS)

# Node.js and Claude Code (copied from this machine, for the test only) on the Linux programs' disk.
check-claude: kernel $(DITTO_CPIO) $(BOOT_MBR) $(BOOT_LOADER) $(TOOLS_DIR)/mkrootfs $(TOOLS_DIR)/mkdisk $(TOOLS_DIR)/claudetest
	@$(MAKE) --no-print-directory $(BOOT_MBR) $(BOOT_LOADER) > /dev/null
	@timeout 2400 $(TOOLS_DIR)/claudetest $(BUILD)/ditto.bin $(DITTO_CPIO) $(BOOT_MBR) $(BOOT_LOADER)

check-win: kernel $(DITTO_CPIO) $(TOOLS_DIR)/wintest $(TOOLS_DIR)/glibcver
	@$(TOOLS_DIR)/glibcver check-cpio $(DITTO_ROOT_GLIBC) $(DITTO_CPIO)
	@timeout 520 $(TOOLS_DIR)/wintest $(BUILD)/ditto.bin $(DITTO_CPIO) $(FONT_SRC)

# fish in Ditto's terminal, on a disk root that has it (tools/fishtest.c):
# Hangul, a wide character edited in the middle, autosuggestions, Tab.
check-fish: kernel $(DITTO_CPIO) $(BOOT_MBR) $(BOOT_LOADER) $(TOOLS_DIR)/mkrootfs $(TOOLS_DIR)/mkdisk $(TOOLS_DIR)/fishtest
	@$(MAKE) -s fish-debs; timeout 900 $(TOOLS_DIR)/fishtest $(BUILD)/ditto.bin $(DITTO_CPIO) $(BOOT_MBR) $(BOOT_LOADER) $(FONT_SRC)

# FUSE as a desktop user uses it: fusermount3, squashfuse, mounts going away
# with their daemon (tools/fusetest.c; the kernel side is user/tests/fuse.c).
check-fuse: kernel $(DITTO_CPIO) $(BOOT_MBR) $(BOOT_LOADER) $(TOOLS_DIR)/mkrootfs $(TOOLS_DIR)/mkdisk $(TOOLS_DIR)/mksqfs $(TOOLS_DIR)/fusetest $(BUILD)/user/test/fuse
	@$(MAKE) --no-print-directory $(BOOT_MBR) $(BOOT_LOADER) > /dev/null
	@$(MAKE) -s fish-debs; timeout 1800 $(TOOLS_DIR)/fusetest $(BUILD)/ditto.bin $(DITTO_CPIO) $(BOOT_MBR) $(BOOT_LOADER) $(BUILD)/user/test/fuse

# AppImages from GitHub releases, for check-appimage (APPIMAGE_FILES): two
# real ones, Neovim 0.10.3 (the old runtime, which loads libfuse.so.2) and
# 0.11.5 (the static runtime, which calls fusermount3), and AppImageKit 6's
# AppImageAssistant, a type 1 AppImage (ISO 9660) whose runtime the test
# reuses for one of its own.  They are only ever run inside Ditto, under
# QEMU.  A file that cannot be fetched (or does not match) is skipped.
APPIMAGE_DIR   := $(BUILD)/appimages
APPIMAGE_GET   := neovim/neovim/releases/download/v0.10.3/nvim.appimage=nvim-0.10.3.AppImage \
                  neovim/neovim/releases/download/v0.11.5/nvim-linux-x86_64.appimage=nvim-0.11.5.AppImage \
                  AppImage/AppImageKit/releases/download/6/AppImageAssistant_6-x86_64.AppImage=AppImageAssistant_6.AppImage
APPIMAGE_SHA256 := ce5f6462d4fa7150cc90c593955f66f7707ab5edc1d18f87413ea482e096c24e \
                   7a4adf657f0b775ee4f4de6c94353b4a0548a3c6b31049a20538e05d4eea411a \
                   e792fa6ba1dd81de6438844fde39aa12d6b6d15238154ec46baf01da1c92d59f
appimage-files:
	@mkdir -p $(APPIMAGE_DIR); set -- $(APPIMAGE_SHA256); for p in $(APPIMAGE_GET); do \
	    f=$(APPIMAGE_DIR)/$${p#*=}; \
	    if [ ! -s "$$f" ]; then curl -fsSL -o "$$f.part" "https://github.com/$${p%%=*}" && \
	        echo "$$1  $$f.part" | sha256sum -c --quiet - && mv "$$f.part" "$$f" || \
	        { rm -f "$$f.part"; echo "appimage-files: $$(basename $$f)를 받지 못했습니다 (그것 없이 시험합니다)"; }; fi; shift; done
export APPIMAGE_FILES := $(abspath $(APPIMAGE_DIR))

# AppImages as on a Linux desktop (tools/appimagetest.c): type 1 and type 2
# (old and new runtime) run through FUSE as the user, and without FUSE
# (--appimage-extract-and-run); pkg install puts one in ~/Applications and
# the launcher (its tile, on the screen) and pkg remove takes it out;
# ~/.local/share/applications and Flatpak's exports in the launcher; the
# file manager's offer to integrate one.
check-appimage: kernel $(DITTO_CPIO) $(BOOT_MBR) $(BOOT_LOADER) $(TOOLS_DIR)/mkrootfs $(TOOLS_DIR)/mkdisk $(TOOLS_DIR)/mksqfs $(TOOLS_DIR)/mkiso $(TOOLS_DIR)/appimagetest
	@$(MAKE) --no-print-directory $(BOOT_MBR) $(BOOT_LOADER) > /dev/null
	@$(MAKE) -s fish-debs appimage-files; timeout 2400 $(TOOLS_DIR)/appimagetest $(BUILD)/ditto.bin $(DITTO_CPIO) $(BOOT_MBR) $(BOOT_LOADER) $(FONT_SRC)


# PCI on QEMU's q35 (ECAM; PCIe root ports, so extended capabilities and
# FLR) and on pc (port I/O only), with an NVMe disk (MSI-X), a virtio-rng
# no driver takes, and the edu device for the linuxkpi's PCI driver test:
# every in-kernel test on each (kernel/test/test_pci.c,
# kernel/linux/test/test_lkpi_pci.c).  q35 has 5 GiB, so that RAM lies above
# 4 GiB and 32-bit DMA masks matter (kernel/linux/test/test_lkpi_dma.c).
# Then one user-space test on q35 with edu: a process maps the device of a
# Linux-style driver (kernel/linux/test/lkpi_testdev.c, with lkpi_testdev),
# touches edu's registers through it, and gets SIGBUS once the driver
# revokes the mapping (user/tests/lkpi_mmap.c).
check-pci: kernel $(BUILD)/test-initramfs.cpio
	@truncate -s 16M $(BUILD)/pci-nvme.img
	@for m in q35 pc; do \
	    if [ $$m = q35 ]; then b1=,bus=rp1; b2=,bus=rp2; \
	        ports="-device pcie-root-port,id=rp1,chassis=1,slot=1 -device pcie-root-port,id=rp2,chassis=2,slot=2 -m 5G"; \
	    else b1=; b2=; ports=; fi; \
	    timeout 180 $(QEMU) $(QEMU_FLAGS) -machine $$m -nic none $$ports -device edu \
	        -drive if=none,id=nv0,file=$(BUILD)/pci-nvme.img,format=raw -device nvme,serial=ktest,drive=nv0$$b1 \
	        -device virtio-rng-pci$$b2 -kernel $(BUILD)/ditto.bin -append ktest \
	        -display none -serial file:$(BUILD)/ktest-pci-$$m.log; st=$$?; \
	    echo "check-pci: $$m"; grep -E '^ktest: .*(pci|FAIL)|^ktest: [0-9]+ tests|FAILED|^    skipped' $(BUILD)/ktest-pci-$$m.log; \
	    test $$st -eq 1 || exit 1; \
	done
	@timeout 120 $(QEMU) $(QEMU_FLAGS) -machine q35 -nic none -device edu -kernel $(BUILD)/ditto.bin \
	    -initrd $(BUILD)/test-initramfs.cpio -append "panic=exit console=ttyS0 initarg=lkpi_mmap lkpi_testdev" \
	    -display none -serial file:$(BUILD)/utest-pci.log; st=$$?; \
	    echo "check-pci: q35, a process mapping a Linux driver's device"; \
	    grep -E '^lkpi-mmap:|^  (ok  |FAIL|skipped)|^    |^\[ (PASS|FAIL) \]' $(BUILD)/utest-pci.log; \
	    grep -q '^\[ PASS \] lkpi_mmap' $(BUILD)/utest-pci.log && ! grep -q '^  skipped' $(BUILD)/utest-pci.log && \
	    test $$st -eq 1

# Run the in-kernel unit tests; exit status 0 means every test passed.
# isa-debug-exit turns the kernel's code c into (c << 1) | 1.
check: kernel
	@timeout 120 $(QEMU) $(QEMU_FLAGS) -kernel $(BUILD)/ditto.bin -append ktest \
	    -display none -serial file:$(BUILD)/ktest.log; st=$$?; \
	    grep -E '^ktest:|FAILED|    ' $(BUILD)/ktest.log; \
	    test $$st -eq 1

# Boot with utest as PID 1 and run every user-space test program.
# utest exits with the number of failures; the kernel turns init's exit
# into QEMU's exit code (1 when it was 0).
# The unit tests and the kernel's own tests again on modern CPU models
# (Zen 4, and everything QEMU can emulate), with XSAVE, AVX-512 and the rest.
check-cpus: kernel $(BUILD)/test-initramfs.cpio
	@for c in EPYC-Genoa max; do echo "== CPU $$c"; $(MAKE) -s test CPU=$$c CPUS=$(CPUS) || exit 1; \
	    $(MAKE) -s check CPU=$$c || exit 1; done

test: kernel $(BUILD)/test-initramfs.cpio
	@timeout 300 $(QEMU) $(QEMU_FLAGS) -kernel $(BUILD)/ditto.bin \
	    -initrd $(BUILD)/test-initramfs.cpio -append "panic=exit console=ttyS0$(if $(T), initarg=$(T))" \
	    -display none -serial file:$(BUILD)/utest.log; st=$$?; \
	    sed -n '/^utest:/,$$p' $(BUILD)/utest.log; \
	    test $$st -eq 1

# The update signing key (build/update-key) outlives make clean: a new key
# would make every Ditto already installed refuse the next update.
clean:
	@if [ -d $(BUILD) ]; then find $(BUILD) -mindepth 1 -maxdepth 1 ! -name update-key -exec rm -rf {} +; fi

-include $(KERNEL_OBJ:.o=.d)

# ---------------------------------------------------------------- disk image
# Ditto's own BIOS boot loader (boot/) and a bootable disk image: write
# build/ditto.img to a USB stick and a PC boots it.  See docs/booting.md.
BOOT_MBR    := $(BUILD)/boot/mbr.bin
BOOT_LOADER := $(BUILD)/boot/loader.bin
DISK_IMG    := $(BUILD)/ditto.img
DISK_CMDLINE ?=
DISK_TIMEOUT ?= 3

$(BUILD)/boot/%.o: boot/%.S boot/bootfmt.h
	@mkdir -p $(dir $@)
	@echo "  AS16     $<"
	@$(CC) --target=i386-unknown-none -c $< -o $@

$(BOOT_MBR): $(BUILD)/boot/mbr.o
	@$(LD) -m elf_i386 --image-base=0 -Ttext=0x7C00 -e _start --oformat=binary $< -o $@

$(BOOT_LOADER): $(BUILD)/boot/loader.o boot/boot.ld
	@$(LD) -m elf_i386 -T boot/boot.ld --oformat=binary $< -o $@

# The UEFI boot loader, BOOTX64.EFI (boot/efi.c): a PE program, so clang
# for the Windows target and lld-link, as for the Windows programs.  With
# it the disk image gets an EFI system partition and boots on UEFI PCs
# too; without those tools the image is BIOS-only, as before.
EFI_CC     ?= clang
EFI_LINK   ?= lld-link
EFI_CFLAGS := --target=x86_64-pc-windows-msvc -O2 -ffreestanding -fno-stack-protector -mno-red-zone \
              -fshort-wchar -fno-builtin -mgeneral-regs-only -Wall -Wextra $(WERROR)
BOOT_EFI   := $(BUILD)/boot/BOOTX64.EFI
HAVE_EFI   := $(shell command -v $(EFI_CC) >/dev/null && command -v $(EFI_LINK) >/dev/null && echo yes)

$(BUILD)/boot/efitramp.obj: boot/efitramp.S
	@mkdir -p $(dir $@)
	@echo "  AS       $<"
	@$(EFI_CC) --target=x86_64-pc-windows-msvc -c $< -o $@

$(BUILD)/boot/efi.obj: boot/efi.c boot/bootfmt.h
	@mkdir -p $(dir $@)
	@echo "  CC EFI   $<"
	@$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/boot/efi-copy.obj: boot/efi.c boot/bootfmt.h
	@mkdir -p $(dir $@)
	@$(EFI_CC) $(EFI_CFLAGS) -DEFI_TEST_COPY -c $< -o $@

$(BUILD)/boot/%.EFI: $(BUILD)/boot/efitramp.obj
	@echo "  LINK     $@"
	@$(EFI_LINK) /nologo /subsystem:efi_application /entry:efi_main /nodefaultlib \
	    /out:$@ $(filter %.obj,$^)
$(BOOT_EFI): $(BUILD)/boot/efi.obj
$(BUILD)/boot/BOOTX64-copy.EFI: $(BUILD)/boot/efi-copy.obj

efi: $(BOOT_EFI)

disk: $(DISK_IMG)
$(DISK_IMG): $(BOOT_MBR) $(BOOT_LOADER) $(BUILD)/ditto.bin $(DITTO_CPIO) $(TOOLS_DIR)/mkdisk \
             $(if $(HAVE_EFI),$(BOOT_EFI))
	@$(TOOLS_DIR)/mkdisk --mbr $(BOOT_MBR) --loader $(BOOT_LOADER) --kernel $(BUILD)/ditto.bin \
	    --initrd $(DITTO_CPIO) --cmdline "$(DISK_CMDLINE)" --timeout $(DISK_TIMEOUT) \
	    $(if $(HAVE_EFI),--efi $(BOOT_EFI)) -o $@

# An update file, build/ditto-update.img: the kernel, the initramfs and the
# boot loaders with their SHA-256 (tools/mkupdate.c), what `ditto update`
# puts on an installed disk (user/sbin/ditto.c, docs/booting.md).
UPDATE_IMG   := $(BUILD)/ditto-update.img
UPDATE_LABEL ?= Ditto $(shell date +%Y-%m-%d) $(shell git -c safe.directory='*' log -1 --format=%h 2>/dev/null)
update-image: $(UPDATE_IMG)
$(UPDATE_IMG): $(BUILD)/ditto.bin $(DITTO_CPIO) $(BOOT_MBR) $(BOOT_LOADER) $(TOOLS_DIR)/mkupdate $(if $(HAVE_EFI),$(BOOT_EFI))
	@$(TOOLS_DIR)/mkupdate --kernel $(BUILD)/ditto.bin --initrd $(DITTO_CPIO) --mbr $(BOOT_MBR) \
	    --loader $(BOOT_LOADER) $(if $(HAVE_EFI),--efi $(BOOT_EFI)) --label "$(UPDATE_LABEL)" -o $@

# A signed update bundle (tools/mkbundle.c, docs/update.md): the update file,
# its MANIFEST and MANIFEST.SIG, in build/update-bundle; update-serve gives
# it to Ditto in QEMU (127.0.0.1:8790 here, 10.0.2.2:8790 there) and
# update-usb copies it onto a stick: make update-usb USB=/media/나/STICK.
UPDATE_BUNDLE := $(BUILD)/update-bundle
UPDATE_PORT   ?= 8790
update-bundle: $(UPDATE_BUNDLE)/MANIFEST
$(UPDATE_BUNDLE)/MANIFEST: $(UPDATE_IMG) $(TOOLS_DIR)/mkbundle $(UPDATE_PUB) $(DITTO_BUILD) rootfs/lib/ditto/packages
	@$(TOOLS_DIR)/mkbundle --selftest > /dev/null || { $(TOOLS_DIR)/mkbundle --selftest; exit 1; }
	@$(TOOLS_DIR)/mkbundle --key $(UPDATE_KEY) --update $(UPDATE_IMG) \
	    --commit "$$(sed -n 's/^commit=//p' $(DITTO_BUILD))" --time "$$(sed -n 's/^time=//p' $(DITTO_BUILD))" \
	    --refresh rootfs/lib/ditto/packages -o $(UPDATE_BUNDLE)
update-serve: $(UPDATE_BUNDLE)/MANIFEST $(TOOLS_DIR)/updserve
	@$(TOOLS_DIR)/updserve $(UPDATE_BUNDLE) $(UPDATE_PORT)
update-usb: $(UPDATE_BUNDLE)/MANIFEST
	@test -n "$(USB)" && test -d "$(USB)" || { echo "make update-usb USB=USB메모리를-붙인-폴더"; exit 2; }
	@mkdir -p "$(USB)/ditto-update" && cp $(UPDATE_BUNDLE)/MANIFEST $(UPDATE_BUNDLE)/MANIFEST.SIG $(UPDATE_BUNDLE)/UPDATE.IMG "$(USB)/ditto-update/" && sync
	@echo "$(USB)/ditto-update 에 넣었습니다. Ditto에서: sudo ditto update"

# Update a Ditto disk in place with this build, so that it boots the new
# kernel from its own boot menu (no KERNEL=1): make update-disk
# DISK=dist/ditto.qcow2.  QEMU starts the new kernel once with the update
# file as a second disk (tools/dist/run.sh update, without a window).
update-disk: $(UPDATE_IMG) kernel $(DITTO_CPIO)
	@test -n "$(DISK)" || { echo "make update-disk DISK=경로/ditto.qcow2"; exit 2; }
	@HEADLESS=1 DISK="$(abspath $(DISK))" UPDATE_IMG="$(abspath $(UPDATE_IMG))" \
	    KERNEL_BIN="$(abspath $(BUILD)/ditto.bin)" KERNEL_INITRD="$(abspath $(DITTO_CPIO))" \
	    QEMU="$(QEMU)" sh tools/dist/run.sh update

# A folder to boot Ditto from without building it (docs/quickstart.md):
# the images, run.sh / run.bat, and with QUAKE_GAME / Q3_GAME a games disk.
dist: kernel $(DITTO_CPIO) $(DISK_IMG) $(TOOLS_DIR)/mkdisk $(UPDATE_IMG) $(if $(LINUX),$(TOOLS_DIR)/mkrootfs)
	@$(if $(LINUX),$(MAKE) -s fish-debs)
	@# fish is the login shell the terminal opens: a disk without it is not one to hand out
	@$(if $(LINUX),for f in $(FISH_DEBS); do test -s "$$f" || { \
	    echo "dist: $$f가 없어 fish 없는 디스크가 됩니다. 받을 수 있을 때 다시 하세요 (make fish-debs)"; exit 1; }; done)
	@TOOLS=$(TOOLS_DIR) sh tools/mkdist.sh dist $(BUILD)/ditto.bin $(DITTO_CPIO) $(DISK_IMG) \
	    --update $(UPDATE_IMG) \
	    $(if $(QUAKE_GAME),--quake $(QUAKE_OUT)/glquake.exe $(QUAKE_GAME)) \
	    $(if $(Q3_GAME),--q3 $(Q3_OUT) $(Q3_GAME)) \
	    $(if $(LINUX),--linux --boot $(BOOT_MBR) $(BOOT_LOADER) $(if $(HAVE_EFI),$(BOOT_EFI),-) $(if $(FIREFOX),--firefox $(FIREFOX)))

# Boot the disk image the way a PC would: BIOS, MBR, Ditto's loader.
run-disk: $(DISK_IMG)
	$(QEMU) $(QEMU_FLAGS) -drive file=$(DISK_IMG),format=raw,if=virtio,snapshot=on -serial stdio $(RUN_NET) $(RUN_SOUND) $(RUN_INPUT)

# The boot test again, but through the BIOS and the boot loader, setting
# the command line in the loader's editor over the serial line.
check-boot-disk: $(DISK_IMG) $(TOOLS_DIR)/boottest
	@QEMU="$(QEMU)" QEMU_FLAGS="$(QEMU_FLAGS)" $(TOOLS_DIR)/boottest --disk $(DISK_IMG)

# ditto update (tools/updatetest.c): a disk from before the boot menu, made
# with the boot loaders and mkdisk of commit $(V1_REV) (taken from git into
# build/v1), moved to the menu, both loaders, power cuts mid-update.
V1_REV := 8301419
V1_DIR := $(BUILD)/v1
$(V1_DIR)/.built:
	@mkdir -p $(V1_DIR)
	@echo "  GIT      $(V1_REV): the boot loaders and mkdisk before the boot menu"
	@for f in boot/mbr.S boot/loader.S boot/efi.c tools/mkdisk.c; do \
	    git -c safe.directory='*' show $(V1_REV):$$f > $(V1_DIR)/$$(basename $$f) || exit 1; done
	@$(CC) --target=i386-unknown-none -c $(V1_DIR)/mbr.S -o $(V1_DIR)/mbr.o
	@$(LD) -m elf_i386 --image-base=0 -Ttext=0x7C00 -e _start --oformat=binary $(V1_DIR)/mbr.o -o $(V1_DIR)/mbr.bin
	@$(CC) --target=i386-unknown-none -c $(V1_DIR)/loader.S -o $(V1_DIR)/loader.o
	@$(LD) -m elf_i386 -T boot/boot.ld --oformat=binary $(V1_DIR)/loader.o -o $(V1_DIR)/loader.bin
	@$(HOST_CC) $(HOST_CFLAGS) -Itools $(V1_DIR)/mkdisk.c tools/fat32.c tools/tool.c -o $(V1_DIR)/mkdisk -lm
	@if [ -n "$(HAVE_EFI)" ]; then $(EFI_CC) $(EFI_CFLAGS) -c $(V1_DIR)/efi.c -o $(V1_DIR)/efi.obj && \
	    $(EFI_LINK) /nologo /subsystem:efi_application /entry:efi_main /nodefaultlib \
	    /out:$(V1_DIR)/BOOTX64.EFI $(V1_DIR)/efi.obj $(BUILD)/boot/efitramp.obj; fi
	@touch $@

check-update: kernel $(DITTO_CPIO) $(TOOLS_DIR)/mkupdate $(TOOLS_DIR)/updatetest $(TOOLS_DIR)/mkbundle $(UPDATE_PUB)
	@$(MAKE) --no-print-directory $(BOOT_MBR) $(BOOT_LOADER) $(if $(HAVE_EFI),$(BOOT_EFI) $(BUILD)/boot/efitramp.obj) $(V1_DIR)/.built > /dev/null
	@$(TOOLS_DIR)/mkbundle --selftest
	@UPDATE_KEY=$(UPDATE_KEY) OVMF_CODE=$(OVMF_CODE) OVMF_VARS=$(OVMF_VARS) QEMU="$(QEMU)" timeout 3600 $(TOOLS_DIR)/updatetest $(BUILD)/ditto.bin \
	    $(DITTO_CPIO) $(BOOT_MBR) $(BOOT_LOADER) $(if $(HAVE_EFI),$(BOOT_EFI),-) $(V1_DIR)

# ditto install (tools/installtest.c): an emulated NVMe disk with an ESP, Windows
# and Linux partitions and free space; listing, dry runs, refusals, the three
# modes, each checked on the host and booted from the NVMe disk through OVMF;
# then ditto update on the installed disk (a power cut mid-way, rollback), and
# an install during which the firmware faults in a runtime call (efi=test-fault-set).
check-install: kernel $(DITTO_CPIO) $(BOOT_MBR) $(BOOT_LOADER) $(TOOLS_DIR)/mkdisk $(DFS_HOST) $(TOOLS_DIR)/fatcheck \
               $(TOOLS_DIR)/mkupdate $(TOOLS_DIR)/installtest $(if $(HAVE_EFI),$(BOOT_EFI))
	@if [ -z "$(HAVE_EFI)" ]; then echo "check-install: skipped (needs clang and lld-link for BOOTX64.EFI)"; exit 0; fi; \
	OVMF_CODE=$(OVMF_CODE) OVMF_VARS=$(OVMF_VARS) QEMU="$(QEMU)" timeout 3600 $(TOOLS_DIR)/installtest $(BUILD)/ditto.bin \
	    $(DITTO_CPIO) $(BOOT_MBR) $(BOOT_LOADER) $(BOOT_EFI) $(TOOLS_DIR)/mkdisk $(BUILD)/host/mkfs.dittofs $(TOOLS_DIR)/fatcheck $(TOOLS_DIR)/mkupdate

# The installer app (user/win/dinstall.c), driven on the screen: installtest
# makes the NVMe disk and the stick (--make-images), tools/dinstalltest.c
# uses the app on them (the tile only when live, refused rows, a wrong name
# keeping Install disabled, then a mode (b) install), and installtest
# --check-app checks the installed disk on the host and boots it.
DINSTALL_DIR := $(BUILD)/dinstall-test
INSTALLTEST_ARGS = $(BUILD)/ditto.bin $(DITTO_CPIO) $(BOOT_MBR) $(BOOT_LOADER) $(BOOT_EFI) $(TOOLS_DIR)/mkdisk \
	$(BUILD)/host/mkfs.dittofs $(TOOLS_DIR)/fatcheck $(TOOLS_DIR)/mkupdate
check-dinstall: kernel $(DITTO_CPIO) $(BOOT_MBR) $(BOOT_LOADER) $(TOOLS_DIR)/mkdisk $(DFS_HOST) $(TOOLS_DIR)/fatcheck \
               $(TOOLS_DIR)/mkupdate $(TOOLS_DIR)/installtest $(TOOLS_DIR)/dinstalltest $(if $(HAVE_EFI),$(BOOT_EFI))
	@if [ -z "$(HAVE_EFI)" ]; then echo "check-dinstall: skipped (needs clang and lld-link for BOOTX64.EFI)"; exit 0; fi; \
	rm -rf $(DINSTALL_DIR) && \
	QEMU="$(QEMU)" timeout 600 $(TOOLS_DIR)/installtest --make-images $(DINSTALL_DIR) $(INSTALLTEST_ARGS) && \
	QEMU="$(QEMU)" timeout 1500 $(TOOLS_DIR)/dinstalltest $(BUILD)/ditto.bin $(DITTO_CPIO) $(DINSTALL_DIR) $(FONT_SRC) && \
	OVMF_CODE=$(OVMF_CODE) OVMF_VARS=$(OVMF_VARS) QEMU="$(QEMU)" timeout 900 $(TOOLS_DIR)/installtest --check-app $(DINSTALL_DIR) $(INSTALLTEST_ARGS) && \
	rm -rf $(DINSTALL_DIR)

# The same disk through UEFI firmware (OVMF) and BOOTX64.EFI, on QEMU's two
# machines: q35 with the kernel put in place by the loader, and the older
# pc machine with a loader built to move it on the way out of UEFI, the
# path taken when a PC's firmware keeps its own data at 1 MiB.
OVMF_CODE ?= $(firstword $(wildcard /usr/share/OVMF/OVMF_CODE_4M.fd /usr/share/OVMF/OVMF_CODE.fd /usr/share/edk2/ovmf/OVMF_CODE.fd))
OVMF_VARS ?= $(firstword $(wildcard /usr/share/OVMF/OVMF_VARS_4M.fd /usr/share/OVMF/OVMF_VARS.fd /usr/share/edk2/ovmf/OVMF_VARS.fd))
UEFI_COPY_IMG := $(BUILD)/ditto-uefi-copy.img
$(UEFI_COPY_IMG): $(BOOT_MBR) $(BOOT_LOADER) $(BUILD)/ditto.bin $(BUILD)/ditto-initramfs.cpio $(TOOLS_DIR)/mkdisk \
                  $(BUILD)/boot/BOOTX64-copy.EFI
	@$(TOOLS_DIR)/mkdisk --mbr $(BOOT_MBR) --loader $(BOOT_LOADER) --kernel $(BUILD)/ditto.bin \
	    --initrd $(BUILD)/ditto-initramfs.cpio --timeout 1 --efi $(BUILD)/boot/BOOTX64-copy.EFI -o $@
check-boot-uefi: $(DISK_IMG) $(UEFI_COPY_IMG) $(TOOLS_DIR)/fat32test $(TOOLS_DIR)/boottest $(TOOLS_DIR)/fatcheck
	@if [ -z "$(HAVE_EFI)" ] || [ -z "$(OVMF_CODE)" ] || [ -z "$(OVMF_VARS)" ]; then \
	    echo "check-boot-uefi: skipped (needs clang, lld-link and OVMF)"; exit 0; fi; \
	$(TOOLS_DIR)/fat32test && $(TOOLS_DIR)/fatcheck check $(DISK_IMG) && \
	OVMF_CODE=$(OVMF_CODE) OVMF_VARS=$(OVMF_VARS) UEFI_MACHINE=q35 QEMU="$(QEMU)" QEMU_FLAGS="$(QEMU_FLAGS)" \
	    $(TOOLS_DIR)/boottest --uefi $(DISK_IMG) && \
	OVMF_CODE=$(OVMF_CODE) OVMF_VARS=$(OVMF_VARS) UEFI_MACHINE=pc UEFI_COPY=1 QEMU="$(QEMU)" QEMU_FLAGS="$(QEMU_FLAGS)" \
	    $(TOOLS_DIR)/boottest --uefi $(UEFI_COPY_IMG)

# Boot with a virtio-net card on QEMU's user network and use it: DHCP,
# ping, HTTP both ways, nc, UDP.  See tools/nettest.c.
# Every card driver: virtio-net and the Intel PRO/1000 family.
NET_CARDS ?= virtio-net-pci e1000 e1000e
check-net: kernel $(DITTO_CPIO) $(TOOLS_DIR)/nettest
	@for c in $(NET_CARDS); do \
	    timeout 400 env NET_CARD=$$c QEMU="$(QEMU)" QEMU_FLAGS="$(QEMU_FLAGS)" \
	        $(TOOLS_DIR)/nettest $(BUILD)/ditto.bin $(DITTO_CPIO) || exit 1; done

# Settings: the app changes settings of every kind, the machine starts
# again, and what was set is still there and in effect.  /etc and /root
# live on a disk that outlives the machine (tools/settings-rc.sh), as they
# do when Ditto's root is on its disk.  See tools/settingstest.c.
SETTINGS_TEST_CPIO := $(BUILD)/settings-test.cpio
$(SETTINGS_TEST_CPIO): $(DITTO_CPIO) tools/settings-rc.sh rootfs/etc/rc $(TOOLS_DIR)/mkcpio
	$(call msg,CPIO,$@)
	$(Q)$(TOOLS_DIR)/mkcpio $@ +$(DITTO_CPIO) etc/rc=tools/settings-rc.sh lib/ditto/rc.real=rootfs/etc/rc keep/
check-settings: kernel $(SETTINGS_TEST_CPIO) $(TOOLS_DIR)/settingstest $(TOOLS_DIR)/mkfs.dittofs
	@timeout 900 $(TOOLS_DIR)/settingstest $(BUILD)/ditto.bin $(SETTINGS_TEST_CPIO) $(FONT_SRC)

# ---- The NVIDIA kernel (docs/nvidia.md steps 5 and 6) ----
# `make kernel NVIDIA=1 NVSRC=<open-gpu-kernel-modules checkout>` also
# builds build/ditto-nvidia.elf and .bin: the kernel with NVIDIA's glue
# (kernel-open/nvidia and kernel-open/nvidia-modeset, compiled against
# the linuxkpi by tools/nvglue.sh) and cores (nv-kernel.o from
# tools/nvcore.sh, nv-modeset-kernel.o from tools/nvmodeset.sh) linked
# in, and kernel/linux/nvidia/start.c, which runs nvidia_init_module and
# then nvidia-modeset's nvkms_init at boot.
# The default kernel (build/ditto.elf) never contains NVIDIA code.
NV_START := $(BUILD)/kernel/linux/nvidia/start.o
ifeq ($(NVIDIA),1)
kernel: $(BUILD)/ditto-nvidia.bin
endif
$(BUILD)/nvidia/nv-kernel.o:
	@test -n "$(NVSRC)" || { echo "NVIDIA=1 needs NVSRC=<open-gpu-kernel-modules checkout>"; exit 1; }
	sh tools/nvcore.sh $(NVSRC) $(BUILD)/nvidia
# Every glue file must compile and link: then they go into one object.
$(BUILD)/nvidia/glue.o: $(BUILD)/ditto.elf $(BUILD)/nvidia/nv-kernel.o $(wildcard kernel/linux/include/*/*.h kernel/linux/include/*/*/*.h kernel/linux/nvidia/*.h kernel/linux/nvidia/conftest/*.h) tools/nvglue.sh
	@test -n "$(NVSRC)" || { echo "NVIDIA=1 needs NVSRC=<open-gpu-kernel-modules checkout>"; exit 1; }
	@sh tools/nvglue.sh $(NVSRC) $(BUILD)/nvidia/glue $(CC) $(BUILD)/ditto.elf > $(BUILD)/nvidia/glue.log 2>&1 || { cat $(BUILD)/nvidia/glue.log; exit 1; }
	@tail -n 1 $(BUILD)/nvidia/glue.log
	@! grep -q '^FAILED' $(BUILD)/nvidia/glue/summary.txt || { grep '^FAILED' $(BUILD)/nvidia/glue/summary.txt; exit 1; }
	$(call msg,LD,$@)
	$(Q)$(LD) -r -o $@ $$(awk '$$1 == "ok" { print "$(BUILD)/nvidia/glue/" $$2 ".o" }' $(BUILD)/nvidia/glue/summary.txt)
$(BUILD)/nvidia/nv-modeset-kernel.o: tools/nvmodeset.sh
	@test -n "$(NVSRC)" || { echo "NVIDIA=1 needs NVSRC=<open-gpu-kernel-modules checkout>"; exit 1; }
	sh tools/nvmodeset.sh $(NVSRC) $(BUILD)/nvidia
# nvidia-modeset's glue links against nvidia's (nvidia_get_rm_ops and the
# rest of what nvidia.ko exports are plain calls in one kernel).
$(BUILD)/nvidia/modeset.o: $(BUILD)/nvidia/glue.o $(BUILD)/nvidia/nv-modeset-kernel.o $(wildcard kernel/linux/include/*/*.h kernel/linux/include/*/*/*.h kernel/linux/nvidia/*.h kernel/linux/nvidia/conftest/*.h) tools/nvglue.sh
	@test -n "$(NVSRC)" || { echo "NVIDIA=1 needs NVSRC=<open-gpu-kernel-modules checkout>"; exit 1; }
	@sh tools/nvglue.sh $(NVSRC) $(BUILD)/nvidia/modeset-glue $(CC) $(BUILD)/ditto.elf nvidia-modeset > $(BUILD)/nvidia/modeset-glue.log 2>&1 || { cat $(BUILD)/nvidia/modeset-glue.log; exit 1; }
	@tail -n 1 $(BUILD)/nvidia/modeset-glue.log
	@! grep -q '^FAILED' $(BUILD)/nvidia/modeset-glue/summary.txt || { grep '^FAILED' $(BUILD)/nvidia/modeset-glue/summary.txt; exit 1; }
	$(call msg,LD,$@)
	$(Q)$(LD) -r -o $@ $$(awk '$$1 == "ok" { print "$(BUILD)/nvidia/modeset-glue/" $$2 ".o" }' $(BUILD)/nvidia/modeset-glue/summary.txt)
$(NV_START): kernel/linux/nvidia/start.c
	@mkdir -p $(dir $@)
	$(call msg,CC,$<)
	$(Q)$(CC) $(LKPI_CFLAGS) -c $< -o $@
NV_OBJ := $(NV_START) $(BUILD)/nvidia/glue.o $(BUILD)/nvidia/nv-kernel.o $(BUILD)/nvidia/modeset.o $(BUILD)/nvidia/nv-modeset-kernel.o
$(BUILD)/ditto-nvidia.elf: $(KERNEL_OBJ) $(NV_OBJ) kernel/arch/x86_64/kernel.ld $(TOOLS_DIR)/gen_kallsyms
	$(call msg,LD,$@)
	$(Q)$(TOOLS_DIR)/gen_kallsyms > $(BUILD)/nvidia/kallsyms0.S
	$(Q)$(CC) $(KERNEL_ASFLAGS) -c $(BUILD)/nvidia/kallsyms0.S -o $(BUILD)/nvidia/kallsyms0.o
	$(Q)$(KLD) -o $(BUILD)/nvidia/pass1.elf $(KERNEL_OBJ) $(NV_OBJ) $(BUILD)/nvidia/kallsyms0.o
	$(Q)$(NM) -n $(BUILD)/nvidia/pass1.elf > $(BUILD)/nvidia/pass1.nm
	$(Q)$(TOOLS_DIR)/gen_kallsyms $(BUILD)/nvidia/pass1.nm > $(BUILD)/nvidia/kallsyms.S
	$(Q)$(CC) $(KERNEL_ASFLAGS) -c $(BUILD)/nvidia/kallsyms.S -o $(BUILD)/nvidia/kallsyms.o
	$(Q)$(KLD) -o $@ $(KERNEL_OBJ) $(NV_OBJ) $(BUILD)/nvidia/kallsyms.o
$(BUILD)/ditto-nvidia.bin: $(BUILD)/ditto-nvidia.elf
	$(call msg,OBJCOPY,$@)
	$(Q)$(OBJCOPY) -O binary $< $@

# Boot the NVIDIA kernel in QEMU, which has no NVIDIA GPU: nvidia's
# module init makes /proc/driver/nvidia, initialises RM, counts no
# device and unwinds with -ENODEV; nvidia-modeset is then not loaded, as
# modprobe would not load it on Linux; the kernel goes on.  The
# lkpi_nvidia and lkpi_nvidia_modeset ktests check what was left and the
# interfaces that work without a GPU.  Skips without NVSRC.
check-nvidia:
	@if [ -z "$(NVSRC)" ]; then echo "check-nvidia: skipped (no NVSRC=<open-gpu-kernel-modules checkout>)"; exit 0; fi; \
	$(MAKE) --no-print-directory kernel NVIDIA=1 NVSRC=$(NVSRC) || exit 1; \
	timeout 180 $(QEMU) $(QEMU_FLAGS) -machine q35 -m 2G -kernel $(BUILD)/ditto-nvidia.bin -append ktest=lkpi_nvidia \
	    -display none -serial file:$(BUILD)/ktest-nvidia.log; st=$$?; \
	grep -E 'NVRM|nvidia|^ktest:|FAILED|    ' $(BUILD)/ktest-nvidia.log; \
	test $$st -eq 1
.PHONY: check-nvidia

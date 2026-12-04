CC ?= cc
CFLAGS ?= -O2
BUILD ?= build
PREFIX ?= /usr/local
SBINDIR ?= $(PREFIX)/sbin
CORE ?= ../quartz-core
LIB ?= ../libquartz
CONTRACT ?= ../quartz-contract
SECURITY ?= ../quartz-security
FLAGS = $(CPPFLAGS) $(CFLAGS) -std=c17 -Wall -Wextra -Wpedantic

.PHONY: all install check vm check-vm check-log-boots
all: $(BUILD)/garnet

install: all
	install -d "$(DESTDIR)$(SBINDIR)"
	install -m 0755 "$(BUILD)/garnet" "$(DESTDIR)$(SBINDIR)/garnet"

check: all
	python3 test/check.py "$(BUILD)/garnet"

$(BUILD):
	mkdir -p "$@"

$(BUILD)/garnet: garnet.c manifest.c manifest.h control.h | $(BUILD)
	$(CC) $(FLAGS) $(LDFLAGS) -o "$@" garnet.c manifest.c

$(BUILD)/quartz-core: $(CORE)/core.c $(CORE)/log-store.c $(CORE)/log-store.h $(SECURITY)/policy.c $(SECURITY)/policy.h control.h manifest.h $(LIB)/local.h $(LIB)/quartz.h | $(BUILD)
	$(CC) $(FLAGS) $(LDFLAGS) -I. -I$(LIB) -I$(SECURITY) -o "$@" "$<" "$(CORE)/log-store.c" "$(SECURITY)/policy.c"

$(BUILD)/service-smoke: $(CONTRACT)/service-smoke.c $(LIB)/quartz.c $(LIB)/quartz.h $(LIB)/local.h | $(BUILD)
	$(CC) $(FLAGS) $(LDFLAGS) -I$(LIB) -o "$@" "$<" "$(LIB)/quartz.c"

$(BUILD)/init: test/init.c | $(BUILD)
	$(CC) $(FLAGS) $(LDFLAGS) -o "$@" "$<"

$(BUILD)/fixture: test/fixture.c $(LIB)/quartz.c $(LIB)/quartz.h $(LIB)/local.h | $(BUILD)
	$(CC) $(FLAGS) $(LDFLAGS) -I$(LIB) -o "$@" "$<" "$(LIB)/quartz.c"

$(BUILD)/log-smoke: test/log-smoke.c $(LIB)/quartz.c $(LIB)/quartz.h $(LIB)/local.h | $(BUILD)
	$(CC) $(FLAGS) $(LDFLAGS) -I$(LIB) -o "$@" "$<" "$(LIB)/quartz.c"

$(BUILD)/quartz-logs: $(LIB)/quartz-logs.c $(LIB)/quartz.c $(LIB)/quartz.h $(LIB)/local.h | $(BUILD)
	$(CC) $(FLAGS) $(LDFLAGS) -I$(LIB) -o "$@" "$<" "$(LIB)/quartz.c"

vm:
	$(MAKE) BUILD="$(abspath $(BUILD))/vm" LDFLAGS="$(LDFLAGS) -static" all \
		"$(abspath $(BUILD))/vm/init" "$(abspath $(BUILD))/vm/fixture" \
		"$(abspath $(BUILD))/vm/quartz-core" "$(abspath $(BUILD))/vm/service-smoke" \
		"$(abspath $(BUILD))/vm/log-smoke" "$(abspath $(BUILD))/vm/quartz-logs"
	mkdir -p "$(BUILD)/vm/dev" "$(BUILD)/vm/proc" "$(BUILD)/vm/run" "$(BUILD)/vm/logs" "$(BUILD)/vm/sys/fs/cgroup"
	guile --no-auto-compile compile-manifest.scm test/services.scm > "$(BUILD)/vm/services.tsv"
	"$(BUILD)/vm/garnet" --check "$(BUILD)/vm/services.tsv"
	cd "$(BUILD)/vm" && printf '%s\n' init garnet quartz-core service-smoke log-smoke quartz-logs fixture services.tsv dev proc run logs sys sys/fs sys/fs/cgroup | \
		cpio --quiet -o -H newc > ../garnet-initramfs.cpio

check-vm: vm
	test -f "$(KERNEL)"
	timeout 60 qemu-system-x86_64 -m 256 -display none -serial stdio \
		-no-reboot -kernel "$(KERNEL)" -initrd "$(BUILD)/garnet-initramfs.cpio" \
		-append 'console=ttyS0 quiet panic=1' > "$(BUILD)/vm.log" 2>&1
	cat "$(BUILD)/vm.log"
	grep -q 'boot log API authorization passed' "$(BUILD)/vm.log"
	grep -q 'example uid=0 session=0 output: garnet fixture forced failure' "$(BUILD)/vm.log"
	grep -q 'example uid=0 session=0 exit: code=1' "$(BUILD)/vm.log"
	test "$$(grep -c 'example uid=0 session=0 start:' "$(BUILD)/vm.log")" -gt 1
	awk '/garnet smoke passed/ { passed = 1 } \
		passed && /garnet fixture received SIGTERM/ { stopped = 1 } \
		stopped && /reboot: Power down/ { down = 1 } \
		END { exit !down }' "$(BUILD)/vm.log"

check-log-boots: vm
	sh test/log-boots.sh "$(KERNEL)" "$(BUILD)/garnet-initramfs.cpio" "$(BUILD)/vm/quartz-core"

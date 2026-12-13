# Orange Lockout - build with QNX SDP 8.0 (qcc). Load the SDP environment first
# (qnxsdp-env.sh on Linux/macOS, qnxsdp-env.bat on Windows), then:
#   make                 -> build-x86_64/  (QNX 8.0 on QEMU x86_64)
#   make ARCH=aarch64le  -> build-aarch64le/
ARCH ?= x86_64
CC = qcc
CFLAGS = -Vgcc_nto$(ARCH) -O2 -Wall
OUT = build-$(ARCH)
BINS = contactor lockd keeper requester hvtech tablet

all: $(addprefix $(OUT)/,$(BINS))

$(OUT)/tablet: LDLIBS = -lsocket

$(OUT)/%: src/%.c src/hv.h | $(OUT)
	$(CC) $(CFLAGS) -o $@ $< $(LDLIBS)

$(OUT):
	-mkdir $(OUT)

clean:
	-rm -rf $(OUT)

.PHONY: all clean

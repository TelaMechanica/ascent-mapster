# Convenience wrapper. BUILD_ALL.sh and RUN_TESTS.sh at the package root are the
# canonical entry points; this exists so `make` does the obvious thing.
TOP := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/..)

.PHONY: all bin test test-full clean reproduce
all: bin

bin:
	cd $(TOP) && ./BUILD_ALL.sh

test:
	cd $(TOP) && ./RUN_TESTS.sh

test-full:
	cd $(TOP) && ./RUN_TESTS.sh full

# Prove the build is byte-identical on this toolchain.
reproduce:
	cd $(TOP) && ./BUILD_ALL.sh >/dev/null && sha256sum bin/* > /tmp/.rep_a
	cd $(TOP) && ./BUILD_ALL.sh >/dev/null && sha256sum bin/* > /tmp/.rep_b
	diff /tmp/.rep_a /tmp/.rep_b && echo "REPRODUCIBLE" || (echo "NOT REPRODUCIBLE"; exit 1)

clean:
	rm -rf $(TOP)/build/host $(TOP)/bin/*

# tests -- the library's own test suite.
#
# Most of it is socketless on purpose: the protocol, the WebSocket codec, the
# AEAD decorator, and the login state machine are all driven in one process
# with buffers between the two halves, so they build and run under wasm as
# readily as under gcc. nc_udp_test is the exception and needs real loopback
# sockets, so it is native-only.
#
#   make run-tests

ROOT := $(dir $(lastword $(MAKEFILE_LIST)))

# --- microser: the IDL codecs, compiled from microser_proto.idl at build ---
# Socketless, so it builds and runs under wasm like the other core tests.
# The .idl is the only checked-in source; the .c/.h are generated into
# BUILDDIR. Two rules rather than one grouped `&:` target, so the header gets
# its own recipe and macOS's GNU Make 3.81 rebuilds consumers when it changes.
EXECUTABLES += microser_test
microser_test_DIR := $(ROOT)
microser_test_SRCS = microser_test.c
microser_test_GENERATED_SRCS = microser_proto.c
microser_test_GENERATED_HDRS = microser_proto.h
microser_test_CPPFLAGS = $(NETCHAN_IDL_INC)
microser_test_LDFLAGS.Emscripten = -sWASM_ASYNC_COMPILATION=0

$(BUILDDIR)/$(microser_test_DIR)microser_proto.c : \
		$(microser_test_DIR)microser_proto.idl $(MICROSER_GEN_DEPS)
	$(MICROSER_GEN) $< $(BUILDDIR)/$(microser_test_DIR)microser_proto
$(BUILDDIR)/$(microser_test_DIR)microser_proto.h : \
		$(BUILDDIR)/$(microser_test_DIR)microser_proto.c ; @touch -c $@

define microser_test_TESTCMD
$(microser_test_RUN)
endef
TEST_TARGETS += microser_test

# The same .idl also compiles to Free Pascal. When the Pascal toolchain is on
# (NETCHAN_PASCAL=1, the switch the bindings use), run microser_pascal.sh right
# after the C test: it generates both languages from microser_proto.idl, builds
# and runs them, and diffs the encoded bytes to prove the two codecs agree on
# the wire. It needs fpc and is never run under emscripten, which fpc does not
# target. Set QEMU_ARM (and FPC_ARM=1 with an arm-capable fpc) to fold an arm32
# cross build into the same comparison; see the script header.
ifeq ($(NETCHAN_PASCAL),1)
ifneq ($(_TARGET_OS),Emscripten)
define microser_test_TESTCMD
$(microser_test_RUN)
FPC="$(FPC)" sh $(microser_test_DIR)microser_pascal.sh
endef
endif
endif

# --- protocol core: connect, channels, loss, reorder, flow control ---
EXECUTABLES += netchan_test
netchan_test_DIR := $(ROOT)
netchan_test_SRCS = netchan_test.c
netchan_test_LIBS = netchan_core
# Under emscripten, compile the wasm synchronously so `node test.js` loads it
# from the filesystem instead of via fetch() (which node's global fetch breaks).
netchan_test_LDFLAGS.Emscripten = -sWASM_ASYNC_COMPILATION=0
define netchan_test_TESTCMD
$(netchan_test_RUN)
endef
TEST_TARGETS += netchan_test

# --- the core built with reassembly compiled out (NETCHAN_NO_REASSEMBLY) ---
# A unity translation unit: it #includes netchan.c with the option on, so it
# carries its own core at the smaller layout rather than linking netchan_core,
# which is built the normal way. Proves the option both builds and behaves: a
# single-datagram message still crosses, a fragmented one is dropped and
# counted. Socketless, so it runs under wasm like the other core tests.
EXECUTABLES += netchan_noreasm_test
netchan_noreasm_test_DIR := $(ROOT)
netchan_noreasm_test_SRCS = netchan_noreasm_test.c
netchan_noreasm_test_CPPFLAGS = $(NETCHAN_SRC_INC)
netchan_noreasm_test_LDFLAGS.Emscripten = -sWASM_ASYNC_COMPILATION=0
define netchan_noreasm_test_TESTCMD
$(netchan_noreasm_test_RUN)
endef
TEST_TARGETS += netchan_noreasm_test

# --- the fuzz harness, replaying its checked-in corpus ---
# Built with FUZZ_STANDALONE, which supplies a main() that feeds each file to
# the same entry point libFuzzer drives. That keeps the corpus useful to every
# compiler in the matrix rather than only to clang, and turns a crash the
# fuzzer once found into an ordinary regression test. To fuzz for real:
#
#   clang -fsanitize=fuzzer,address,undefined -Isrc -Itransport \
#       tests/fuzz_netchan_feed.c src/netchan.c -o fuzz_feed
#   ./fuzz_feed tests/fuzz_corpus
EXECUTABLES += fuzz_netchan_feed
fuzz_netchan_feed_DIR := $(ROOT)
fuzz_netchan_feed_SRCS = fuzz_netchan_feed.c
fuzz_netchan_feed_LIBS = netchan_core
fuzz_netchan_feed_CPPFLAGS = -DFUZZ_STANDALONE
fuzz_netchan_feed_LDFLAGS.Emscripten = -sWASM_ASYNC_COMPILATION=0
define fuzz_netchan_feed_TESTCMD
$(fuzz_netchan_feed_RUN) $(fuzz_netchan_feed_DIR)fuzz_corpus/*
endef
TEST_TARGETS += fuzz_netchan_feed

# --- WebSocket codec: RFC 6455 known-answer plus frame round-trip ---
EXECUTABLES += nc_ws_test
nc_ws_test_DIR := $(ROOT)
nc_ws_test_SRCS = nc_ws_test.c
nc_ws_test_LIBS = nc_ws
nc_ws_test_LDFLAGS.Emscripten = -sWASM_ASYNC_COMPILATION=0
define nc_ws_test_TESTCMD
$(nc_ws_test_RUN)
endef
TEST_TARGETS += nc_ws_test

ifneq ($(_TARGET_OS),Emscripten)

# --- nc_udp over two live loopback sockets ---
EXECUTABLES += nc_udp_test
nc_udp_test_DIR := $(ROOT)
nc_udp_test_SRCS = nc_udp_test.c
nc_udp_test_LIBS = netchan_core nc_udp
define nc_udp_test_TESTCMD
$(nc_udp_test_RUN)
endef
TEST_TARGETS += nc_udp_test

# --- the encrypted decorator: handshake, replay, identity keys ---
EXECUTABLES += nc_crypto_test
nc_crypto_test_DIR := $(ROOT)
nc_crypto_test_SRCS = nc_crypto_test.c
nc_crypto_test_LIBS = netchan_core nc_crypto monocypher
define nc_crypto_test_TESTCMD
$(nc_crypto_test_RUN)
endef
TEST_TARGETS += nc_crypto_test

# --- the login, both halves in one process with a queue between them ---
EXECUTABLES += test_nc_auth
test_nc_auth_DIR := $(ROOT)
test_nc_auth_SRCS = test_nc_auth.c
test_nc_auth_LIBS = nc_auth monocypher
define test_nc_auth_TESTCMD
$(test_nc_auth_RUN)
endef
TEST_TARGETS += test_nc_auth

# --- the interactive method: forms, cancelling, cleanup, resumption ---
EXECUTABLES += test_nc_auth_ia
test_nc_auth_ia_DIR := $(ROOT)
test_nc_auth_ia_SRCS = test_nc_auth_ia.c
test_nc_auth_ia_LIBS = nc_auth monocypher
define test_nc_auth_ia_TESTCMD
$(test_nc_auth_ia_RUN)
endef
TEST_TARGETS += test_nc_auth_ia

# --- the discovery packet: built, parsed, and fed hostile input ---
EXECUTABLES += test_nc_beacon
test_nc_beacon_DIR := $(ROOT)
test_nc_beacon_SRCS = test_nc_beacon.c
test_nc_beacon_LIBS = nc_beacon
define test_nc_beacon_TESTCMD
$(test_nc_beacon_RUN)
endef
TEST_TARGETS += test_nc_beacon

# --- the nat helpers: STUN binding and the room-code codec ---
EXECUTABLES += test_nc_nat
test_nc_nat_DIR := $(ROOT)
test_nc_nat_SRCS = test_nc_nat.c
test_nc_nat_LIBS = nc_nat
define test_nc_nat_TESTCMD
$(test_nc_nat_RUN)
endef
TEST_TARGETS += test_nc_nat

# --- the hole-punch session and punch packet ---
EXECUTABLES += test_nc_reach
test_nc_reach_DIR := $(ROOT)
test_nc_reach_SRCS = test_nc_reach.c
test_nc_reach_LIBS = nc_reach
define test_nc_reach_TESTCMD
$(test_nc_reach_RUN)
endef
TEST_TARGETS += test_nc_reach

# --- the five on-disk formats, in a temporary directory ---
EXECUTABLES += test_keystore
test_keystore_DIR := $(ROOT)
test_keystore_SRCS = test_keystore.c
test_keystore_LIBS = nc_keystore monocypher
define test_keystore_TESTCMD
$(test_keystore_RUN)
endef
TEST_TARGETS += test_keystore

# --- parser fuzz targets: one per auxiliary untrusted-byte decoder ---
# Same FUZZ_STANDALONE shape as fuzz_netchan_feed: a main() replays a corpus so
# every compiler in the matrix runs it, and a crash the fuzzer finds becomes a
# checked-in regression. Real fuzzing uses clang -fsanitize=fuzzer against the
# same entry point.
EXECUTABLES += fuzz_beacon
fuzz_beacon_DIR := $(ROOT)
fuzz_beacon_SRCS = fuzz_beacon.c
fuzz_beacon_LIBS = nc_beacon
fuzz_beacon_CPPFLAGS = -DFUZZ_STANDALONE
define fuzz_beacon_TESTCMD
$(fuzz_beacon_RUN) $(fuzz_beacon_DIR)fuzz_beacon_corpus/*
endef
TEST_TARGETS += fuzz_beacon

EXECUTABLES += fuzz_stun
fuzz_stun_DIR := $(ROOT)
fuzz_stun_SRCS = fuzz_stun.c
fuzz_stun_LIBS = nc_nat
fuzz_stun_CPPFLAGS = -DFUZZ_STANDALONE
define fuzz_stun_TESTCMD
$(fuzz_stun_RUN) $(fuzz_stun_DIR)fuzz_stun_corpus/*
endef
TEST_TARGETS += fuzz_stun

EXECUTABLES += fuzz_reach
fuzz_reach_DIR := $(ROOT)
fuzz_reach_SRCS = fuzz_reach.c
fuzz_reach_LIBS = nc_reach
fuzz_reach_CPPFLAGS = -DFUZZ_STANDALONE $(NETCHAN_SRC_INC)
define fuzz_reach_TESTCMD
$(fuzz_reach_RUN) $(fuzz_reach_DIR)fuzz_reach_corpus/*
endef
TEST_TARGETS += fuzz_reach

EXECUTABLES += fuzz_auth
fuzz_auth_DIR := $(ROOT)
fuzz_auth_SRCS = fuzz_auth.c
fuzz_auth_LIBS = nc_auth monocypher
fuzz_auth_CPPFLAGS = -DFUZZ_STANDALONE
define fuzz_auth_TESTCMD
$(fuzz_auth_RUN) $(fuzz_auth_DIR)fuzz_auth_corpus/*
endef
TEST_TARGETS += fuzz_auth

EXECUTABLES += fuzz_keystore
fuzz_keystore_DIR := $(ROOT)
fuzz_keystore_SRCS = fuzz_keystore.c
fuzz_keystore_LIBS = nc_keystore monocypher
fuzz_keystore_CPPFLAGS = -DFUZZ_STANDALONE
define fuzz_keystore_TESTCMD
$(fuzz_keystore_RUN) $(fuzz_keystore_DIR)fuzz_keystore_corpus/*
endef
TEST_TARGETS += fuzz_keystore

# --- the multi-peer server layer: admission, demux, reap, capacity ---
# Socketless like the core tests: a plain core connection stands in for a
# client and the two halves are pumped in one process. It links nc_server, so
# it follows that layer out of a wasm build.
EXECUTABLES += nc_server_test
nc_server_test_DIR := $(ROOT)
nc_server_test_SRCS = nc_server_test.c
nc_server_test_LIBS = nc_server netchan_core monocypher
define nc_server_test_TESTCMD
$(nc_server_test_RUN)
endef
TEST_TARGETS += nc_server_test

# --- the server admission surface, replaying its checked-in corpus ---
# Same FUZZ_STANDALONE shape as fuzz_netchan_feed: a main() feeds each corpus
# file to the entry point libFuzzer drives, so a crash the fuzzer once found
# stays in the tree as a regression test. To fuzz for real:
#
#   clang -fsanitize=fuzzer,address,undefined -Isrc -Iserver \
#       tests/fuzz_server_admit.c server/nc_server.c src/netchan.c \
#       third_party/monocypher/monocypher.c -o fuzz_admit
#   ./fuzz_admit tests/fuzz_server_corpus
EXECUTABLES += fuzz_server_admit
fuzz_server_admit_DIR := $(ROOT)
fuzz_server_admit_SRCS = fuzz_server_admit.c
fuzz_server_admit_LIBS = nc_server netchan_core monocypher
fuzz_server_admit_CPPFLAGS = -DFUZZ_STANDALONE
define fuzz_server_admit_TESTCMD
$(fuzz_server_admit_RUN) $(fuzz_server_admit_DIR)fuzz_server_corpus/*
endef
TEST_TARGETS += fuzz_server_admit

endif

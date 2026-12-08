# server -- nc_server, a multi-peer front end for a netchan server.
#
# A sibling of the core, like discovery and nat: it opens no socket and runs no
# timer. It routes datagrams to peers, admits new ones behind a return-
# routability cookie so a spoofed-source flood allocates nothing, pools its
# connections so there is no heap traffic once running, reaps closed peers, and
# wraps netchan_redirect for shard handoff.
#
# It keeps a fixed pool of connections and a cookie secret, so it links the
# core and monocypher (for keyed BLAKE2b and the constant-time compare). Like
# the crypto layer it draws entropy from the OS, which on Windows is
# BCryptGenRandom, so a dependent carries -lbcrypt on the link line. Browsers
# have no business running a server front end, so it is left out of a wasm
# build.

ROOT := $(dir $(lastword $(MAKEFILE_LIST)))

ifneq ($(_TARGET_OS),Emscripten)
LIBRARIES += nc_server
nc_server_DIR := $(ROOT)
nc_server_SRCS = nc_server.c
nc_server_CPPFLAGS = $(NETCHAN_SRC_INC)
nc_server_LIBS = netchan_core monocypher
nc_server_EXPORTED_CPPFLAGS = -I$(nc_server_DIR) $(NETCHAN_SRC_INC)
nc_server_EXPORTED_LDLIBS.Windows_NT = -lbcrypt
endif

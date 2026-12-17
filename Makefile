# UHD Player - Linux/WSL build entry points (from ps5-native-app-boilerplate).
# Copyright (C) 2026 BlackBearReloaded
# SPDX-License-Identifier: GPL-3.0-or-later

SHELL := /bin/bash
.DEFAULT_GOAL := app

-include .env

APP_DEFINITIONS ?=
# Disc libraries built by tools/setup-media-dependencies.sh.
MEDIA := .deps/media/root
APP_INCLUDE_PATHS ?= $(MEDIA)/include
APP_STATIC_ARCHIVES ?= $(MEDIA)/lib/libbluray.a $(MEDIA)/lib/libaacs.a $(MEDIA)/lib/libbdplus.a \
	$(MEDIA)/lib/libudfread.a $(MEDIA)/lib/libdvdnav.a $(MEDIA)/lib/libdvdread.a $(MEDIA)/lib/libdvdcss.a \
	$(MEDIA)/lib/libgcrypt.a $(MEDIA)/lib/libgpg-error.a
APP_IMPORT_STUBS ?=
APP_RUNTIME_MODULES ?=
# Empty selects the pinned ps5-opengl release (tools/fetch-opengl-sdk.sh).
PS5_OPENGL_PREFIX ?=

# The app always builds against ps5-opengl; user APP_* values append.
OPENGL_SDK := .deps/ps5-opengl/current
override APP_DEFINITIONS := $(strip GL_GLEXT_PROTOTYPES=1 $(APP_DEFINITIONS))
override APP_INCLUDE_PATHS := $(strip src $(OPENGL_SDK)/include $(APP_INCLUDE_PATHS))
override APP_STATIC_ARCHIVES := $(strip .deps/ps5-opengl/libps5opengl-group.a $(APP_STATIC_ARCHIVES))
override APP_IMPORT_STUBS := $(strip $(OPENGL_SDK)/lib/libSceAgc.so \
	$(OPENGL_SDK)/lib/libSceAgcDriver.so $(APP_IMPORT_STUBS))
PACBREW_PACKAGES ?=
PACBREW_INCLUDE_PATHS ?=
PACBREW_STATIC_ARCHIVES ?=
# Explicit relative archives avoid pkg-config's whitespace-sensitive prefix
# handling when the project lives in the user's "CD Player" folder.
PACBREW_INCLUDE_PATHS += include
PACBREW_STATIC_ARCHIVES += lib/libavformat.a lib/libavfilter.a lib/libavcodec.a lib/libswscale.a \
	lib/libswresample.a lib/libpostproc.a lib/libavutil.a lib/libx264.a lib/libass.a lib/libfontconfig.a \
	lib/libexpat.a lib/libharfbuzz.a lib/libfreetype.a lib/libfribidi.a lib/libpng16.a lib/libbz2.a \
	lib/libarchive.a lib/libxml2.a lib/liblzma.a lib/libiconv.a lib/libcharset.a \
	lib/libcurl.a lib/libpsl.a lib/libssl.a lib/libcrypto.a lib/libzstd.a lib/libz.a
TITLE_ID ?=
APP_NAME ?=
APP_CATEGORY ?= game
CONTENT_SUFFIX ?=
HOST_CXX ?= clang++
HOST_TEST_CXXFLAGS ?= -std=c++20 -O2 -Wall -Wextra -Wpedantic -Werror \
	-ffunction-sections -fdata-sections
HOST_TEST_LDFLAGS ?= -Wl,--gc-sections
GTEST_ARGS ?=
BUILD_JOBS ?= $(shell nproc 2>/dev/null || echo 2)
USE_CCACHE ?= 1
export BUILD_JOBS USE_CCACHE
export HOST_CXX HOST_TEST_CXXFLAGS HOST_TEST_LDFLAGS
export APP_DEFINITIONS APP_INCLUDE_PATHS APP_STATIC_ARCHIVES APP_IMPORT_STUBS APP_RUNTIME_MODULES
export PS5_OPENGL_PREFIX
export PACBREW_PACKAGES PACBREW_INCLUDE_PATHS PACBREW_STATIC_ARCHIVES
export TITLE_ID APP_NAME APP_CATEGORY CONTENT_SUFFIX

RUNTIME := runtime/libc.prx
RUNTIME_INPUTS := tools/rebuild-libc.sh tools/build-host-tools.sh tools/ninja-build.sh $(wildcard tooling/native/*.cpp tooling/native/*.hpp) $(wildcard tooling/native/runtime/*.txt)
.PHONY: app opengl libc test preview media release
app: $(RUNTIME) opengl media
	@bash tools/build.sh Folder
opengl:
	@bash tools/prepare-opengl.sh
media:
	@bash tools/setup-media-dependencies.sh
$(RUNTIME): $(RUNTIME_INPUTS)
	@bash tools/rebuild-libc.sh
test:
	@bash tools/test-core.sh
	@bash tools/test-engine.sh
	@bash tools/test-numeric-locale.sh
preview:
	@bash tools/preview.sh
release:
	@bash tools/build-uhdplayer.sh

libc:
	@bash tools/rebuild-libc.sh

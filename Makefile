.DEFAULT_GOAL := help

CMAKE ?= cmake
JOBS ?= 4
ZIP_NAME ?= SomethingQt-portable

local_lexbor := out/dependencies/lexbor-3.0.0
LEXBOR_SOURCE_DIR ?= $(if $(wildcard $(local_lexbor)/CMakeLists.txt),$(abspath $(local_lexbor)))

build = "$(CMAKE)" "-DMODE=$(1)" "-DQT_PREFIX=$(QT_PREFIX)" "-DMINGW_BIN=$(MINGW_BIN)" \
	"-DJOBS=$(JOBS)" "-DLEXBOR_SOURCE_DIR=$(LEXBOR_SOURCE_DIR)" "-DCTEST=$(CTEST)" \
	-P tools/build-windows.cmake -- $(CMAKE_ARGS)

# GNU Make sees the positional ZIP name as a second goal.
ifneq ($(filter portable,$(MAKECMDGOALS)),)
archive_goal := $(filter-out portable test help,$(MAKECMDGOALS))
ifneq ($(word 2,$(archive_goal)),)
$(error Supply one ZIP name after portable)
endif
ifneq ($(archive_goal),)
ifeq ($(origin ZIP_NAME),command line)
$(error Supply the ZIP name either positionally or with ZIP_NAME=)
endif
ZIP_NAME := $(archive_goal)
.PHONY: $(archive_goal)
$(archive_goal): portable ;
endif
endif

.PHONY: help portable test

help:
	@echo mingw32-make portable [ZIP_NAME]
	@echo mingw32-make test

portable: export SOMETHING_QT_ZIP_NAME := $(ZIP_NAME)
portable:
	$(call build,portable)

test:
	$(call build,test)

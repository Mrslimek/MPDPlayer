# Sirinia developer shortcuts.
#
# The build directory is configured with --prefix ~/.local by default,
# matching the user-local install layout. Override with e.g.
#   make install PREFIX=/usr/local
#   make build BUILD_DIR=build-rel

BUILD_DIR ?= build
PREFIX ?= $(HOME)/.local
DESKTOP_FILE = $(PREFIX)/share/applications/sirinia.desktop

.PHONY: help setup build rebuild test install uninstall run clean b t i r

help: ## Show this help
	@grep -E '^[a-zA-Z_-]+:.*?## .*$$' $(MAKEFILE_LIST) | sort | awk 'BEGIN {FS = ":.*?## "}; {printf "  %-10s %s\n", $$1, $$2}'

setup: ## Configure the build directory (skipped when it already exists)
	@test -d $(BUILD_DIR) || meson setup $(BUILD_DIR) --prefix $(PREFIX)

build: setup ## Compile the app and the tests
	meson compile -C $(BUILD_DIR)

test: build ## Run the unit tests
	meson test -C $(BUILD_DIR) --print-errorlogs

install: build ## Install to PREFIX and fix the desktop Exec path for launchers without ~/.local/bin in PATH
	meson install -C $(BUILD_DIR)
	@test -f $(DESKTOP_FILE) && sed -i 's|^Exec=sirinia$$|Exec=$(PREFIX)/bin/sirinia|' $(DESKTOP_FILE) || true

uninstall: ## Uninstall from PREFIX (Meson-generated target)
	ninja -C $(BUILD_DIR) uninstall

run: build ## Build, stop any stale instance, and run from the build tree
	-pkill -x sirinia; sleep 1; ./$(BUILD_DIR)/sirinia

rebuild: clean setup build ## Clean reconfigure from scratch and build

clean: ## Remove the build directory
	rm -rf $(BUILD_DIR)

# Short aliases
b: build ## Alias for build
t: test ## Alias for test
i: install ## Alias for install
r: run ## Alias for run

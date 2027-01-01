CXX     ?= g++
PREFIX  ?= $(HOME)/.local
OUT      = fioren-falkon-autohide.so

REAL_FALKON ?= $(shell \
    if [ -x "$(HOME)/.nix-profile/bin/falkon" ]; then \
        real="$$(dirname "$$(readlink -f "$(HOME)/.nix-profile/bin/falkon")")/.falkon-wrapped"; \
        [ -f "$$real" ] || real="$$(readlink -f "$(HOME)/.nix-profile/bin/falkon")"; \
        printf '%s' "$$real"; \
    fi)

# Auto-detect Qt6 base and matching Nix C++ runtime paths from Falkon (zero hardcoded hashes).
QT_BASE ?= $(shell \
    if [ -n "$(REAL_FALKON)" ]; then \
        ldd "$(REAL_FALKON)" 2>/dev/null | awk '/libQt6Widgets\.so\.6/ {sub(/\/lib\/.*/, "", $$3); print $$3; exit}'; \
    fi)
STDCPP_DIR ?= $(shell \
    if [ -n "$(REAL_FALKON)" ]; then \
        ldd "$(REAL_FALKON)" 2>/dev/null | awk '/libstdc\+\+\.so\.6/ {sub(/\/[^\/]+$$/, "", $$3); print $$3; exit}'; \
    fi)

all: $(OUT)

$(OUT): fioren-falkon-autohide.cpp
	@test -n "$(QT_BASE)" -a -d "$(QT_BASE)/include/QtWidgets" || { \
		echo "ERROR: Qt6 headers not found under QT_BASE='$(QT_BASE)'" >&2; exit 1; }
	STD_FLAGS=""; \
	if [ -n "$(STDCPP_DIR)" ]; then STD_FLAGS='-Wl,-rpath,$(STDCPP_DIR) -L$(STDCPP_DIR)'; fi; \
	$(CXX) -O2 -std=c++17 -Wall -Wextra -fPIC -shared \
		-I"$(QT_BASE)/include" \
		-I"$(QT_BASE)/include/QtCore" \
		-I"$(QT_BASE)/include/QtGui" \
		-I"$(QT_BASE)/include/QtWidgets" \
		-Wl,-rpath,"$(QT_BASE)/lib" \
		$$STD_FLAGS \
		-L"$(QT_BASE)/lib" \
		fioren-falkon-autohide.cpp \
		-o $(OUT) -lQt6Widgets -lQt6Gui -lQt6Core

install: $(OUT)
	install -d -m 755 "$(PREFIX)/lib/fioren"
	install -m 755 $(OUT) "$(PREFIX)/lib/fioren/$(OUT)"

clean:
	rm -f $(OUT)

.PHONY: all install clean

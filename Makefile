CXX ?= i686-w64-mingw32-clang++
CXXFLAGS ?= -O2 -shared -static -Wall -Wextra
LDFLAGS ?= -luser32 -lgdi32 -Wl,--enable-stdcall-fixup

OUT_DIR := build
TARGET := $(OUT_DIR)/dsound.dll

.PHONY: all clean

all: $(TARGET)

$(TARGET): src/whshr_fix.cpp src/dsound.def
	@mkdir -p $(OUT_DIR)
	$(CXX) $(CXXFLAGS) src/whshr_fix.cpp src/dsound.def -o $(TARGET) $(LDFLAGS)

clean:
	rm -rf $(OUT_DIR)

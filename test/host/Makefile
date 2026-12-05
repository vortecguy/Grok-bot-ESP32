# Host-side screen previews: make -C test/host preview  (run `pio pkg install` once first for .pio/libdeps).
ROOT := ../..
LIBS := $(ROOT)/.pio/libdeps/fnk0104n
GFX := $(LIBS)/Adafruit GFX Library
U8 := $(LIBS)/U8g2_for_Adafruit_GFX/src
QR := $(ROOT)/lib/qrcodegen/src
CXX ?= c++
CXXFLAGS := -DARDUINO=100 -std=c++17 -O1 -Wall -Wno-unused-function -Istubs -I"$(GFX)" -I"$(U8)" -I$(QR) -I$(ROOT)/src

.PHONY: preview
preview: build/preview
	./build/preview
	cd build && for f in *.ppm; do sips -s format png "$$f" --out "$${f%.ppm}.png" >/dev/null; done

build/preview: preview.cpp $(ROOT)/src/Ui.cpp $(ROOT)/src/Ui.h | build
	cc -O1 -I"$(U8)" -c "$(U8)/u8g2_fonts.c" -o build/u8g2_fonts.o
	cc -O1 -c $(QR)/qrcodegen.c -o build/qrcodegen.o
	$(CXX) $(CXXFLAGS) preview.cpp $(ROOT)/src/Ui.cpp "$(GFX)/Adafruit_GFX.cpp" "$(U8)/U8g2_for_Adafruit_GFX.cpp" build/u8g2_fonts.o build/qrcodegen.o -o $@

build:
	mkdir -p build

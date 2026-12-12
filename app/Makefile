PROG = face_recognition
SOURCES = $(wildcard *.cpp)
OBJECTS = $(SOURCES:.cpp=.o)

PKGS = vdostream bbox glib-2.0 gio-2.0 fcgi axevent libcurl liblarod
CPPFLAGS += $(shell pkg-config --cflags $(PKGS))
CPPFLAGS += -I$(SDKTARGETSYSROOT)/usr/include/opencv4
CXXFLAGS += -O2 -pipe -std=c++17 -Wall -Wextra -Wformat=2 -pthread
LDFLAGS += -L./lib -Wl,-rpath,'$$ORIGIN/lib' -Wl,-rpath-link,./lib
LDLIBS += -lopencv_objdetect -lopencv_dnn -lopencv_imgcodecs -lopencv_imgproc -lopencv_core -pthread
LDLIBS += $(shell pkg-config --libs $(PKGS)) -lm

.PHONY: all clean
all: $(PROG)

$(PROG): $(OBJECTS)
	$(CXX) $(OBJECTS) $(LDFLAGS) $(LDLIBS) -o $@
	$(STRIP) --strip-unneeded $@

%.o: %.cpp
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -c $< -o $@

-include $(OBJECTS:.o=.d)

clean:
	rm -f $(PROG) $(OBJECTS) $(OBJECTS:.o=.d)

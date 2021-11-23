# makefile to build adb-usb2tcp natively for linux:

top_srcdir ?= ../..
srcdir = $(top_srcdir)/adb

include $(top_srcdir)/include.mk

LOCAL_PATH:= $(shell cd $(top_srcdir) && pwd)
adb_version := $(shell git -C $(LOCAL_PATH) rev-parse --short=12 HEAD 2>/dev/null)-android

LOCAL_CFLAGS := -DADB_HOST=1 -Wall -Wno-unused-parameter
LOCAL_CFLAGS += -D_XOPEN_SOURCE -D_GNU_SOURCE -DHAVE_PTHREADS=1
LOCAL_CFLAGS += -DADB_NON_ANDROID=1 -DADB_REVISION='"$(adb_version)"'
LOCAL_CFLAGS += -DPROP_NAME_MAX=32 -DPROP_VALUE_MAX=92 -DALLOW_ADBD_NO_AUTH=1
LOCAL_INCLUDES := -I$(top_srcdir)/include -I$(top_srcdir)/base/include/ -I$(srcdir)

CXXFLAGS = $(OPT_CXXFLAGS) -std=c++14 $(LOCAL_CFLAGS) $(LOCAL_INCLUDES)

LOCAL_MODULE := adb-usb2tcp

all: $(LOCAL_MODULE)

HOST_SRC_FILES := \
    $(srcdir)/fdevent.cpp \
    $(srcdir)/adb_io.cpp \
    $(srcdir)/adb_client.cpp \
    $(srcdir)/adb_utils.cpp \
    $(srcdir)/adb_trace.cpp \
    $(srcdir)/usb_linux.cpp \
    $(srcdir)/transport_usb.cpp \
    $(srcdir)/log-non-android.cpp

LOCAL_SRC_FILES := \
    main.cpp \
    misc.cpp \
    transport_exporter.cpp

OBJS := $(notdir $(HOST_SRC_FILES:.cpp=.o))
OBJS += $(LOCAL_SRC_FILES:.cpp=.o)

%.o: %.cpp
	${CXX} -g -c -fPIC $(CXXFLAGS) $(LFLAGS) $< -o $@

vpath %.cpp $(srcdir)

$(LOCAL_MODULE): $(OBJS)
	${CXX} -fPIC $(CXXFLAGS) $^ -L $(top_srcdir)/libcutils -L $(top_srcdir)/base -lbase -lcutils -lpthread -o $@

clean:
	rm -f $(LOCAL_MODULE) *.o

HOME := $(shell echo ${GSF_HOME})
CC := $(shell echo ${GSF_CC})
AR := $(shell echo ${GSF_AR})
ENV_CFLAGS := $(shell echo ${GSF_CFLAGS})
ENV_LDFLAGS := $(shell echo ${GSF_LDFLAGS})
ENV_EXECFLAGS := $(shell echo ${GSF_EXECFLAGS})

# 如果环境变量未设置，使用默认值
ifeq ($(CC),)
	CC = gcc
endif

ifeq ($(HOME),)
	HOME = $(shell pwd)/../..
endif

# 设置编译选项
ifeq ($(ENV_CFLAGS),)
	CFLAGS = -Wall -O3 -pthread
else
	CFLAGS = $(ENV_CFLAGS)
endif

# 设置链接选项
ifeq ($(ENV_LDFLAGS),)
	LDFLAGS = -g -lm -lpthread -lrt
else
	LDFLAGS = -g $(ENV_LDFLAGS) $(ENV_EXECFLAGS)
endif

#============================================================= 
# 默认目标
#============================================================= 
# 原有目标：evsGetdata 或 apsGetdata
TARG := bin/evsGetdata.exe
# 备选：bin/apsGetdata.exe

#============================================================= 
# EVT2 新增目标
#============================================================= 
EVT2_SENDER := bin/evs_evt2_sender.exe
EVT2_RECEIVER := bin/evs_evt2_receiver.exe

#============================================================= 
# 头文件路径
#============================================================= 
INCS := -I$(HOME) -I$(HOME)/inc -Isrc -Iinc    
			
#============================================================= 
# 原有目标：evsGetdata.c 或 apsGetdata.c
#============================================================= 
SRCS := src/evsGetdata.c
# 备选：src/apsGetdata.c
OBJS := $(patsubst %.c, %.o, $(SRCS))
DEPS := $(patsubst %.o, %.d, $(OBJS))

#============================================================= 
# EVT2 源文件
#============================================================= 
EVT2_COMMON_SRCS := src/evt2_encoder.c src/event_extractor.c src/evt2_network.c
EVT2_SENDER_SRCS := src/evs_evt2_sender.c $(EVT2_COMMON_SRCS)
EVT2_RECEIVER_SRCS := src/evs_evt2_receiver.c $(EVT2_COMMON_SRCS)

EVT2_SENDER_OBJS := $(patsubst %.c, %.o, $(EVT2_SENDER_SRCS))
EVT2_RECEIVER_OBJS := $(patsubst %.c, %.o, $(EVT2_RECEIVER_SRCS))

EVT2_SENDER_DEPS := $(patsubst %.o, %.d, $(EVT2_SENDER_OBJS))
EVT2_RECEIVER_DEPS := $(patsubst %.o, %.d, $(EVT2_RECEIVER_OBJS))

#============================================================= 
# 库文件
#============================================================= 
GSF_CPU_ARCH := $(shell echo ${GSF_CPU_ARCH})
ifneq ($(GSF_CPU_ARCH),)
	LIB_FILES := -L$(HOME)/lib/$(GSF_CPU_ARCH)
else
	LIB_FILES :=
endif

LIBS := 
LIBS += 

#============================================================= 
# 编译规则
#============================================================= 

# 默认目标：编译原有程序
all: $(TARG)

# 编译原有目标（evsGetdata 或 apsGetdata）
$(TARG): $(OBJS)
	@mkdir -p bin
	$(CC) $(LDFLAGS) $(LIB_FILES) -lm -lpthread -lrt -o $@ $(OBJS) $(LIBS)
	@if [ -n "$(GSF_CPU_ARCH)" ]; then \
		mkdir -p $(HOME)/bin/$(GSF_CPU_ARCH); \
		cp $(TARG) $(HOME)/bin/$(GSF_CPU_ARCH)/ -v; \
	fi

# 编译 apsGetdata（备选目标）
aps: SRCS := src/apsGetdata.c
aps: TARG := bin/apsGetdata.exe
aps: clean $(TARG)

#============================================================= 
# EVT2 编译目标
#============================================================= 

# 编译 EVT2 发送端（ARM版本，用于RK3588）
evt2_sender: $(EVT2_SENDER)

$(EVT2_SENDER): $(EVT2_SENDER_OBJS)
	@mkdir -p bin
	@echo "=================================="
	@echo "Building EVT2 Sender..."
	@echo "=================================="
	$(CC) $(LDFLAGS) $(LIB_FILES) -o $@ $(EVT2_SENDER_OBJS) $(LIBS)
	@echo "✅ EVT2 Sender: $@"
	@if [ -n "$(GSF_CPU_ARCH)" ]; then \
		mkdir -p $(HOME)/bin/$(GSF_CPU_ARCH); \
		cp $(EVT2_SENDER) $(HOME)/bin/$(GSF_CPU_ARCH)/ -v; \
		echo "✅ Copied to $(HOME)/bin/$(GSF_CPU_ARCH)/"; \
	fi

# 编译 EVT2 接收端（x86版本，用于PC）
# ⚠️ 警告：此目标受环境变量影响，可能编译成ARM版本！
# 推荐使用 evt2_receiver_x86 代替，它强制使用gcc编译x86
evt2_receiver: $(EVT2_RECEIVER)

$(EVT2_RECEIVER): $(EVT2_RECEIVER_OBJS)
	@mkdir -p bin
	@echo "=================================="
	@echo "Building EVT2 Receiver..."
	@if [ -n "$(GSF_CPU_ARCH)" ]; then \
		echo "⚠️  WARNING: GSF_CPU_ARCH is set to $(GSF_CPU_ARCH)"; \
		echo "⚠️  This may compile for ARM instead of x86!"; \
		echo "⚠️  Use 'make evt2_receiver_x86' instead for guaranteed x86 build."; \
	fi
	@echo "Using compiler: $(CC)"
	@echo "=================================="
	$(CC) $(LDFLAGS) $(LIB_FILES) -o $@ $(EVT2_RECEIVER_OBJS) $(LIBS)
	@echo "✅ EVT2 Receiver: $@"
	@echo "⚠️  Verify architecture: file $@"

# 编译 EVT2 接收端 x86版本（强制使用gcc，忽略环境变量）
evt2_receiver_x86:
	@echo "=================================="
	@echo "Building EVT2 Receiver (x86 - Force)"
	@echo "Compiler: gcc (ignoring GSF_CC)"
	@echo "=================================="
	@mkdir -p bin
	@$(MAKE) -f $(firstword $(MAKEFILE_LIST)) $(EVT2_RECEIVER) \
		CC=gcc \
		CFLAGS="-Wall -O3 -pthread" \
		LDFLAGS="-g -lm -lpthread -lrt" \
		LIB_FILES="" \
		GSF_CPU_ARCH=""
	@echo "✅ EVT2 Receiver (x86): bin/evs_evt2_receiver.exe"

# 编译所有 EVT2 目标
evt2_all: evt2_sender evt2_receiver

#============================================================= 
# EVT2 TCP版本目标（可靠传输 + OpenCV可视化）
#============================================================= 

# TCP通用源文件
EVT2_TCP_COMMON = src/evt2_encoder.c src/event_extractor.c src/evt2_network_tcp.c

# TCP发送端
EVT2_TCP_SENDER = bin/evs_evt2_sender_tcp.exe
EVT2_TCP_SENDER_SRCS = src/evs_evt2_sender_tcp.c $(EVT2_TCP_COMMON)

evt2_tcp_sender: $(EVT2_TCP_SENDER)
$(EVT2_TCP_SENDER): $(EVT2_TCP_SENDER_SRCS)
	@echo "=================================="
	@echo "Building EVT2 TCP Sender ($(GSF_CPU_ARCH))..."
	@echo "=================================="
	mkdir -p $(dir $@)
	$(CC) $(LDFLAGS) $(LIB_FILES) -o $@ $^ $(LIBS)
	@echo "✅ EVT2 TCP Sender: $@"

# TCP接收端（无OpenCV版本，仅终端输出）
EVT2_TCP_RECEIVER_VIZ = bin/evs_evt2_receiver_viz.exe
EVT2_TCP_RECEIVER_VIZ_SRCS = src/evs_evt2_receiver_viz.c $(EVT2_TCP_COMMON)

evt2_tcp_receiver_viz: $(EVT2_TCP_RECEIVER_VIZ)
$(EVT2_TCP_RECEIVER_VIZ): $(EVT2_TCP_RECEIVER_VIZ_SRCS)
	@echo "=================================="
	@echo "Building EVT2 TCP Receiver (x86_64)..."
	@echo "No OpenCV dependency - terminal output only"
	@echo "Compiler: gcc (forced x86, ignoring environment)"
	@echo "=================================="
	@mkdir -p $(dir $@)
	# 使用gcc编译所有C文件（无OpenCV依赖）
	gcc -Wall -O3 -pthread $(INCS) -o $@ $^ -lm -lpthread -lrt
	@echo "✅ EVT2 TCP Receiver (x86_64): $@"

# TCP版本全部目标
evt2_tcp_all: evt2_tcp_sender evt2_tcp_receiver_viz

#============================================================= 
# OpenCV 版本接收端（UDP，带可视化显示）
#============================================================= 

# OpenCV 依赖检测
OPENCV_CFLAGS := $(shell pkg-config --cflags opencv4 2>/dev/null || \
                          pkg-config --cflags opencv 2>/dev/null || \
                          echo "")
OPENCV_LIBS := $(shell pkg-config --libs opencv4 2>/dev/null || \
                       pkg-config --libs opencv 2>/dev/null || \
                       echo "")

# OpenCV 接收端（C++版本）
EVT2_RECEIVER_CV = bin/evs_evt2_receiver_cv.exe
EVT2_RECEIVER_CV_SRCS = src/evs_evt2_receiver_cv.cpp $(EVT2_COMMON_SRCS)

# 检查 OpenCV 是否可用
ifeq ($(OPENCV_LIBS),)
    OPENCV_AVAILABLE = 0
else
    OPENCV_AVAILABLE = 1
endif

evt2_receiver_cv: $(EVT2_RECEIVER_CV)

$(EVT2_RECEIVER_CV): $(EVT2_RECEIVER_CV_SRCS)
	@echo "=================================="
	@echo "Building EVT2 Receiver with OpenCV Display..."
	@if [ -n "$(GSF_CPU_ARCH)" ]; then \
		echo "⚠️  WARNING: GSF_CPU_ARCH is set to $(GSF_CPU_ARCH)"; \
		echo "⚠️  This may compile for ARM instead of x86!"; \
		echo "⚠️  Use 'make evt2_receiver_cv_x86' instead for guaranteed x86 build."; \
	fi
	@echo "Using compiler: g++ (direct, ignoring GSF_CC)"
	@echo "=================================="
	@if [ "$(OPENCV_AVAILABLE)" = "0" ]; then \
		echo "❌ ERROR: OpenCV not found!"; \
		echo ""; \
		echo "Please install OpenCV:"; \
		echo "  Ubuntu/Debian: sudo apt-get install libopencv-dev"; \
		echo "  Or build from source: https://opencv.org/"; \
		echo ""; \
		echo "Verify with: pkg-config --modversion opencv4"; \
		exit 1; \
	fi
	@mkdir -p $(dir $@)
	@echo "OpenCV CFLAGS: $(OPENCV_CFLAGS)"
	@echo "OpenCV LIBS: $(OPENCV_LIBS)"
	@echo "Compiling C++ sources..."
	# 编译C++源文件（强制使用g++，忽略环境变量）
	g++ -std=c++11 -Wall -O3 -pthread $(OPENCV_CFLAGS) $(INCS) \
		-c src/evs_evt2_receiver_cv.cpp -o src/evs_evt2_receiver_cv.o
	# 编译C源文件（EVT2模块，强制使用gcc）
	@echo "Compiling C sources..."
	gcc -Wall -O3 -pthread $(INCS) -c src/evt2_encoder.c -o src/evt2_encoder.o
	gcc -Wall -O3 -pthread $(INCS) -c src/event_extractor.c -o src/event_extractor.o
	gcc -Wall -O3 -pthread $(INCS) -c src/evt2_network.c -o src/evt2_network.o
	# 链接（强制使用g++，忽略环境变量）
	@echo "Linking..."
	g++ -std=c++11 -g -lm -lpthread -lrt -o $@ \
		src/evs_evt2_receiver_cv.o \
		src/evt2_encoder.o \
		src/event_extractor.o \
		src/evt2_network.o \
		$(OPENCV_LIBS) -lm -lpthread -lrt
	@echo "✅ EVT2 Receiver with OpenCV: $@"
	@echo "⚠️  Verify architecture: file $@"

# OpenCV 接收端 x86版本（强制使用x86编译器，忽略环境变量）
evt2_receiver_cv_x86:
	@echo "=================================="
	@echo "Building EVT2 Receiver with OpenCV (x86 - Force)"
	@echo "Compiler: g++/gcc (ignoring GSF_CC and GSF_CPU_ARCH)"
	@echo "=================================="
	@mkdir -p bin
	@$(MAKE) -f $(firstword $(MAKEFILE_LIST)) $(EVT2_RECEIVER_CV) \
		CC=gcc \
		CFLAGS="-Wall -O3 -pthread" \
		LDFLAGS="-g -lm -lpthread -lrt" \
		LIB_FILES="" \
		GSF_CPU_ARCH=""
	@echo "✅ EVT2 Receiver with OpenCV (x86): bin/evs_evt2_receiver_cv.exe"

#============================================================= 
# EVS H264 RTSP Server（V4L2 → YUV → VENC → RTSP）
#============================================================= 

EVS_H264_RTSP_SERVER = bin/evs_h264_rtsp_server.exe
EVS_H264_RTSP_SRCS = src/evs_h264_rtsp_server.c \
                    src/bayer_to_yuv.c

EVS_H264_RTSP_OBJS := $(patsubst %.c, %.o, $(EVS_H264_RTSP_SRCS))
EVS_H264_RTSP_DEPS := $(patsubst %.o, %.d, $(EVS_H264_RTSP_OBJS))

# RTSP和MPI库（需要参考aps_rtsp_server的链接方式）
# 注意：GSF_CPU_ARCH在文件前面已定义（第73行）
ifeq ($(GSF_CPU_ARCH),)
    EVS_H264_RTSP_LIBS := -lmpi -lm -lpthread -lrt \
                          -lrockit -lasound -lavcodec -lavformat -lavutil -ldrm \
                          -lgraphic_lsf -lmali -lrga -lrockchip_mpp -lswresample -lrknnrt \
                          -lrtsp
    EVS_H264_RTSP_INCS := -I$(HOME) -I$(HOME)/inc -Isrc -Iinc \
                         -I$(HOME)/common/rtsp/inc
else
    EVS_H264_RTSP_LIBS := -L$(HOME)/lib/$(GSF_CPU_ARCH) \
                          -lmpi -lm -lpthread -lrt \
                          -lrockit -lasound -lavcodec -lavformat -lavutil -ldrm \
                          -lgraphic_lsf -lmali -lrga -lrockchip_mpp -lswresample -lrknnrt \
                          -lrtsp
    EVS_H264_RTSP_INCS := -I$(HOME) -I$(HOME)/inc -Isrc -Iinc \
                         -I$(HOME)/mod/mpp/$(GSF_CPU_ARCH)/inc/rksdk \
                         -I$(HOME)/mod/mpp/$(GSF_CPU_ARCH)/inc/common \
                         -I$(HOME)/mod/mpp/$(GSF_CPU_ARCH)/inc/deps \
                         -I$(HOME)/common/rtsp/inc
endif

evs_h264_rtsp_server: $(EVS_H264_RTSP_SERVER)

$(EVS_H264_RTSP_SERVER): $(EVS_H264_RTSP_OBJS)
	@mkdir -p bin
	@echo "=================================="
	@echo "Building EVS H264 RTSP Server..."
	@echo "=================================="
	@if [ -z "$(GSF_CPU_ARCH)" ]; then \
		echo "⚠️  WARNING: GSF_CPU_ARCH not set!"; \
		echo "⚠️  This program requires ARM cross-compilation."; \
		echo "⚠️  Please set up the environment first:"; \
		echo "       source build/rk3588"; \
		exit 1; \
	fi
	@echo "CPU Architecture: $(GSF_CPU_ARCH)"
	@echo "Compiler: $(CC)"
	@echo "=================================="
	$(CC) $(LDFLAGS) -o $@ $(EVS_H264_RTSP_OBJS) $(EVS_H264_RTSP_LIBS)
	@echo "✅ EVS H264 RTSP Server: $@"
	@if [ -n "$(GSF_CPU_ARCH)" ]; then \
		mkdir -p $(HOME)/bin/$(GSF_CPU_ARCH); \
		cp $(EVS_H264_RTSP_SERVER) $(HOME)/bin/$(GSF_CPU_ARCH)/ -v; \
		echo "✅ Copied to $(HOME)/bin/$(GSF_CPU_ARCH)/"; \
	fi

# 编译对象文件的特殊规则（使用扩展的头文件路径）
src/evs_h264_rtsp_server.o: src/evs_h264_rtsp_server.c
	@echo "Compiling $<..."
	$(CC) $(CFLAGS) -c -MMD $< $(EVS_H264_RTSP_INCS) -o $@

src/bayer_to_yuv.o: src/bayer_to_yuv.c
	@echo "Compiling $<..."
	$(CC) $(CFLAGS) -c -MMD $< $(EVS_H264_RTSP_INCS) -o $@

#============================================================= 
# 原始事件传输（方案2：发送端不编码，接收端编码）
#============================================================= 

# 原始事件网络层（新增）
RAW_EVENTS_NETWORK_SRCS = src/evt2_network_raw_events.c

# 原始事件发送端（方案2）
RAW_EVENTS_SENDER = bin/evs_raw_events_sender.exe
RAW_EVENTS_SENDER_SRCS = src/evs_raw_events_sender.c \
                        src/evt2_encoder.c \
                        src/event_extractor.c \
                        $(RAW_EVENTS_NETWORK_SRCS)

evt2_raw_sender: $(RAW_EVENTS_SENDER)

$(RAW_EVENTS_SENDER): $(RAW_EVENTS_SENDER_SRCS)
	@echo "=================================="
	@echo "Building Raw Events Sender (方案2)"
	@echo "发送原始EventCD数组，不进行EVT2编码"
	@echo "=================================="
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INCS) -c src/evs_raw_events_sender.c -o src/evs_raw_events_sender.o
	$(CC) $(CFLAGS) $(INCS) -c src/evt2_encoder.c -o src/evt2_encoder.o
	$(CC) $(CFLAGS) $(INCS) -c src/event_extractor.c -o src/event_extractor.o
	$(CC) $(CFLAGS) $(INCS) -c src/evt2_network_raw_events.c -o src/evt2_network_raw_events.o
	$(CC) $(LDFLAGS) $(LIB_FILES) -o $@ \
		src/evs_raw_events_sender.o \
		src/evt2_encoder.o \
		src/event_extractor.o \
		src/evt2_network_raw_events.o \
		$(LIBS)
	@echo "✅ Raw Events Sender: $@"
	@if [ -n "$(GSF_CPU_ARCH)" ]; then \
		mkdir -p $(HOME)/bin/$(GSF_CPU_ARCH); \
		cp $(RAW_EVENTS_SENDER) $(HOME)/bin/$(GSF_CPU_ARCH)/ -v; \
	fi

# 原始事件接收端（方案2，OpenCV显示）
RAW_EVENTS_RECEIVER_CV = bin/evs_raw_events_receiver_cv.exe
RAW_EVENTS_RECEIVER_CV_SRCS = src/evs_raw_events_receiver_cv.cpp \
                              src/evt2_encoder.c \
                              $(RAW_EVENTS_NETWORK_SRCS)

evt2_raw_receiver_cv: $(RAW_EVENTS_RECEIVER_CV)

$(RAW_EVENTS_RECEIVER_CV): $(RAW_EVENTS_RECEIVER_CV_SRCS)
	@echo "=================================="
	@echo "Building Raw Events Receiver with OpenCV (方案2)"
	@echo "接收原始EventCD数组，接收端进行EVT2编码"
	@echo "=================================="
	@if [ "$(OPENCV_AVAILABLE)" = "0" ]; then \
		echo "❌ ERROR: OpenCV not found!"; \
		exit 1; \
	fi
	@mkdir -p $(dir $@)
	@echo "Compiling C++ source..."
	g++ -std=c++11 -Wall -O3 -pthread $(OPENCV_CFLAGS) $(INCS) \
		-c src/evs_raw_events_receiver_cv.cpp -o src/evs_raw_events_receiver_cv.o
	@echo "Compiling C sources..."
	gcc -Wall -O3 -pthread $(INCS) -c src/evt2_encoder.c -o src/evt2_encoder.o
	gcc -Wall -O3 -pthread $(INCS) -c src/evt2_network_raw_events.c -o src/evt2_network_raw_events.o
	@echo "Linking..."
	g++ -std=c++11 -g -lm -lpthread -lrt -o $@ \
		src/evs_raw_events_receiver_cv.o \
		src/evt2_encoder.o \
		src/evt2_network_raw_events.o \
		$(OPENCV_LIBS) -lm -lpthread -lrt
	@echo "✅ Raw Events Receiver with OpenCV: $@"

# 强制x86版本的原始事件接收端
evt2_raw_receiver_cv_x86:
	@echo "=================================="
	@echo "Building Raw Events Receiver with OpenCV (x86 - Force)"
	@echo "=================================="
	@$(MAKE) -f $(firstword $(MAKEFILE_LIST)) $(RAW_EVENTS_RECEIVER_CV) \
		CC=gcc \
		CFLAGS="-Wall -O3 -pthread" \
		LDFLAGS="-g -lm -lpthread -lrt" \
		LIB_FILES="" \
		GSF_CPU_ARCH=""

# 编译所有目标（原有 + EVT2 UDP + EVT2 TCP + 原始事件方案2）
all_targets: all evt2_all evt2_tcp_all evt2_raw_sender

#============================================================= 
# 编译规则（支持依赖跟踪）
#============================================================= 

# 包含依赖文件
-include $(DEPS)
-include $(EVT2_SENDER_DEPS)
-include $(EVT2_RECEIVER_DEPS)
-include $(EVS_H264_RTSP_DEPS)

# C 文件编译规则
%.o: %.c
	@echo "Compiling $<..."
	$(CC) $(CFLAGS) -c -MMD $< $(INCS) -o $@
  
#============================================================= 
# 清理目标
#============================================================= 

# 清理原有目标
clean:
	@echo "Cleaning original targets..."
	-rm -f $(TARG) $(OBJS) $(DEPS) src/*.bak
	-rm -f bin/apsGetdata.exe

# 清理 EVT2 目标
clean_evt2:
	@echo "Cleaning EVT2 targets..."
	-rm -f $(EVT2_SENDER) $(EVT2_RECEIVER)
	-rm -f $(EVT2_SENDER_OBJS) $(EVT2_RECEIVER_OBJS)
	-rm -f $(EVT2_SENDER_DEPS) $(EVT2_RECEIVER_DEPS)

# 清理 EVT2 TCP 目标
clean_evt2_tcp:
	@echo "Cleaning EVT2 TCP targets..."
	-rm -f $(EVT2_TCP_SENDER) $(EVT2_TCP_RECEIVER_VIZ)
	-rm -f src/evs_evt2_sender_tcp.o src/evs_evt2_receiver_viz.o
	-rm -f src/evt2_network_tcp.o

# 清理 OpenCV 接收端
clean_evt2_cv:
	@echo "Cleaning EVT2 OpenCV receiver..."
	-rm -f $(EVT2_RECEIVER_CV)
	-rm -f src/evs_evt2_receiver_cv.o

# 清理原始事件传输（方案2）
clean_evt2_raw:
	@echo "Cleaning Raw Events targets (方案2)..."
	-rm -f $(RAW_EVENTS_SENDER) $(RAW_EVENTS_RECEIVER_CV)
	-rm -f src/evs_raw_events_sender.o
	-rm -f src/evs_raw_events_receiver_cv.o
	-rm -f src/evt2_network_raw_events.o

# 清理EVS H264 RTSP Server
clean_evs_h264_rtsp:
	@echo "Cleaning EVS H264 RTSP Server..."
	-rm -f $(EVS_H264_RTSP_SERVER)
	-rm -f $(EVS_H264_RTSP_OBJS)
	-rm -f $(EVS_H264_RTSP_DEPS)

# 清理所有
clean_all: clean clean_evt2 clean_evt2_tcp clean_evt2_cv clean_evt2_raw clean_evs_h264_rtsp
	@echo "Cleaning all build files..."
	-rm -rf bin/
	-find src -name "*.o" -delete
	-find src -name "*.d" -delete
	-find src -name "*.bak" -delete

#============================================================= 
# 帮助信息
#============================================================= 

help:
	@echo "=========================================="
	@echo "Build System - EVS V4L2 Sample"
	@echo "=========================================="
	@echo ""
	@echo "Original Targets:"
	@echo "  make              - Build evsGetdata.exe"
	@echo "  make aps          - Build apsGetdata.exe"
	@echo "  make clean        - Clean original targets"
	@echo ""
	@echo "EVT2 UDP Targets:"
	@echo "  make evt2_sender        - Build EVT2 sender (UDP)"
	@echo "  make evt2_receiver      - Build EVT2 receiver (UDP)"
	@echo "  make evt2_receiver_x86  - Build EVT2 receiver (强制x86) ⭐"
	@echo "  make evt2_all           - Build both UDP targets"
	@echo "  make clean_evt2         - Clean UDP targets"
	@echo ""
	@echo "EVT2 TCP Targets (可靠传输，无OpenCV依赖):"
	@echo "  make evt2_tcp_sender          - Build TCP sender (ARM)"
	@echo "  make evt2_tcp_receiver_viz    - Build TCP receiver (x86, terminal output)"
	@echo "  make evt2_tcp_all             - Build both TCP targets"
	@echo "  make clean_evt2_tcp           - Clean TCP targets"
	@echo ""
	@echo "EVT2 OpenCV Display Targets (UDP + 可视化):"
	@echo "  make evt2_receiver_cv         - Build receiver with OpenCV display"
	@echo "  make evt2_receiver_cv_x86     - Build receiver with OpenCV (强制x86) ⭐"
	@echo "  make clean_evt2_cv            - Clean OpenCV receiver"
	@echo ""
	@echo "原始事件传输（方案2：发送端不编码，接收端编码）:"
	@echo "  make evt2_raw_sender          - Build raw events sender (发送原始EventCD数组)"
	@echo "  make evt2_raw_receiver_cv     - Build raw events receiver with OpenCV"
	@echo "  make evt2_raw_receiver_cv_x86 - Build raw events receiver (强制x86) ⭐"
	@echo "  make clean_evt2_raw           - Clean raw events targets"
	@echo ""
	@echo "EVS H264 RTSP Server (V4L2 → YUV → VENC → RTSP):"
	@echo "  make evs_h264_rtsp_server     - Build EVS H264 RTSP server (需要ARM交叉编译) ⭐"
	@echo "  make clean_evs_h264_rtsp      - Clean EVS H264 RTSP server"
	@echo ""
	@echo "  ⚠️  注意: evt2_receiver_cv 受环境变量影响，可能编译成ARM版本"
	@echo "      推荐使用 evt2_receiver_cv_x86 以确保编译为x86版本"
	@echo ""
	@echo "Combined Targets:"
	@echo "  make all_targets  - Build all (original + UDP + TCP)"
	@echo "  make clean_all    - Clean all build files"
	@echo ""
	@echo "Usage Scenarios:"
	@echo "  场景1：在ARM环境下编译发送端"
	@echo "    source build/rk3588"
	@echo "    make evt2_sender"
	@echo ""
	@echo "  场景2：在ARM环境下编译x86接收端"
	@echo "    source build/rk3588"
	@echo "    make evt2_receiver_x86  ⭐ (强制使用gcc)"
	@echo ""
	@echo "  场景3：不设置环境变量，本地编译"
	@echo "    make evt2_receiver"
	@echo ""
	@echo "  场景4：一次性编译ARM发送端+x86接收端"
	@echo "    source build/rk3588"
	@echo "    make evt2_sender"
	@echo "    make evt2_receiver_x86"
	@echo ""
	@echo "  场景5：编译TCP版本（可靠传输，无OpenCV依赖）"
	@echo "    # 发送端（ARM）"
	@echo "    source build/rk3588"
	@echo "    make evt2_tcp_sender"
	@echo ""
	@echo "    # 接收端（x86，终端输出）"
	@echo "    make evt2_tcp_receiver_viz"
	@echo ""
	@echo "  场景6：编译EVS H264 RTSP Server（V4L2 → H264 → RTSP）"
	@echo "    # 需要ARM交叉编译环境"
	@echo "    source build/rk3588"
	@echo "    make evs_h264_rtsp_server"
	@echo "    # 运行：./bin/evs_h264_rtsp_server.exe"
	@echo "    # RTSP URL: rtsp://<SERVER_IP>:8554/evs_h264"
	@echo "=========================================="

.PHONY: all aps evt2_sender evt2_receiver evt2_receiver_x86 evt2_all all_targets clean clean_evt2 clean_all help
/**
 * @file evs_raw_events_sender.c
 * @brief EVS原始事件发送端 - 方案2：发送原始EventCD数组，不进行EVT2编码
 * @description 从V4L2设备读取数据，提取事件，直接发送原始EventCD数组（不编码）
 *              接收端接收后进行EVT2编码
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <signal.h>
#include <sys/time.h>
#include <sys/select.h>

// V4L2相关
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <errno.h>

// EVT2模块
#include "evt2_encoder.h"
#include "event_extractor.h"
#include "evt2_network_raw_events.h"

// ============================================================================
// 配置参数
// ============================================================================

#define DVS_DEV_NAME "/dev/video1"
#define DVS_IMG_WIDTH 4096
#define DVS_IMG_HEIGHT 512
#define DVS_PIXEL_FMT V4L2_PIX_FMT_SBGGR8

#define DEST_IP "192.168.49.179"  // 目标IP地址
#define DEST_PORT 9998            // 目标UDP端口（与EVT2不同，避免冲突）

#define MAX_EVENTS_PER_FRAME (200000)  // 最大事件数/帧
#define BUFFER_COUNT 4                  // V4L2缓冲区数量

// ============================================================================
// V4L2辅助函数（复用evs_evt2_sender.c的实现）
// ============================================================================

struct buffer {
    void   *start;
    size_t  length;
    int     fd;
};

static struct buffer *dvs_buffers = NULL;
static unsigned int n_buffers = 0;
static enum v4l2_buf_type buf_type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
static int dvs_fd = -1;
static uint8_t *prev_frame = NULL;

#define CLEAR(x) memset(&(x), 0, sizeof(x))
#define FMT_NUM_PLANES 1

static int xioctl(int fh, int request, void *arg) {
    int r;
    do {
        r = ioctl(fh, request, arg);
    } while (-1 == r && EINTR == errno);
    return r;
}

static void errno_exit(const char *s) {
    fprintf(stderr, "%s error %d, %s\n", s, errno, strerror(errno));
    exit(EXIT_FAILURE);
}

static void init_device(int fd, int width, int height, int format) {
    struct v4l2_capability cap;
    struct v4l2_format fmt;

    if (-1 == xioctl(fd, VIDIOC_QUERYCAP, &cap)) {
        if (EINVAL == errno) {
            fprintf(stderr, "Not a V4L2 device\n");
            exit(EXIT_FAILURE);
        } else {
            errno_exit("VIDIOC_QUERYCAP");
        }
    }

    if (!(cap.capabilities & V4L2_CAP_VIDEO_CAPTURE) &&
        !(cap.capabilities & V4L2_CAP_VIDEO_CAPTURE_MPLANE)) {
        fprintf(stderr, "Not a video capture device\n");
        exit(EXIT_FAILURE);
    }

    if (cap.capabilities & V4L2_CAP_VIDEO_CAPTURE)
        buf_type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    else if (cap.capabilities & V4L2_CAP_VIDEO_CAPTURE_MPLANE)
        buf_type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    
    printf("V4L2 Buffer Type: %s\n", 
           (buf_type == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE) ? "MPLANE" : "SINGLE_PLANE");

    CLEAR(fmt);
    fmt.type = buf_type;
    fmt.fmt.pix_mp.width = width;
    fmt.fmt.pix_mp.height = height;
    fmt.fmt.pix_mp.pixelformat = format;
    fmt.fmt.pix_mp.field = V4L2_FIELD_NONE;
    fmt.fmt.pix_mp.num_planes = FMT_NUM_PLANES;

    if (-1 == xioctl(fd, VIDIOC_S_FMT, &fmt)) {
        errno_exit("VIDIOC_S_FMT");
    }

    printf("V4L2 Format: %dx%d, fmt=0x%08X, planes=%u\n", 
           fmt.fmt.pix_mp.width, fmt.fmt.pix_mp.height, 
           fmt.fmt.pix_mp.pixelformat, fmt.fmt.pix_mp.num_planes);

    if (fmt.fmt.pix_mp.width != width || fmt.fmt.pix_mp.height != height) {
        fprintf(stderr, "Warning: driver changed resolution from %dx%d to %dx%d\n",
                width, height, fmt.fmt.pix_mp.width, fmt.fmt.pix_mp.height);
    }
}

static void mmap_buffer(int fd) {
    struct v4l2_requestbuffers req;

    CLEAR(req);
    req.count = BUFFER_COUNT;
    req.type = buf_type;
    req.memory = V4L2_MEMORY_MMAP;

    if (-1 == xioctl(fd, VIDIOC_REQBUFS, &req)) {
        if (EINVAL == errno) {
            fprintf(stderr, "Device does not support memory mapping\n");
            exit(EXIT_FAILURE);
        } else {
            errno_exit("VIDIOC_REQBUFS");
        }
    }

    if (req.count < 2) {
        fprintf(stderr, "Insufficient buffer memory\n");
        exit(EXIT_FAILURE);
    }

    dvs_buffers = calloc(req.count, sizeof(*dvs_buffers));

    if (!dvs_buffers) {
        fprintf(stderr, "Out of memory\n");
        exit(EXIT_FAILURE);
    }

    for (n_buffers = 0; n_buffers < req.count; ++n_buffers) {
        struct v4l2_buffer buf;
        struct v4l2_plane planes[FMT_NUM_PLANES];
        
        CLEAR(buf);
        CLEAR(planes);

        buf.type = buf_type;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = n_buffers;

        // 处理多平面格式（MPLANE）
        if (V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE == buf_type) {
            buf.m.planes = planes;
            buf.length = FMT_NUM_PLANES;
        }

        if (-1 == xioctl(fd, VIDIOC_QUERYBUF, &buf)) {
            errno_exit("VIDIOC_QUERYBUF");
        }

        // 根据缓冲区类型获取地址和长度
        if (V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE == buf_type) {
            dvs_buffers[n_buffers].length = buf.m.planes[0].length;
            dvs_buffers[n_buffers].start =
                mmap(NULL, buf.m.planes[0].length,
                     PROT_READ | PROT_WRITE, MAP_SHARED,
                     fd, buf.m.planes[0].m.mem_offset);
        } else {
            dvs_buffers[n_buffers].length = buf.length;
            dvs_buffers[n_buffers].start =
                mmap(NULL, buf.length,
                     PROT_READ | PROT_WRITE, MAP_SHARED,
                     fd, buf.m.offset);
        }

        if (MAP_FAILED == dvs_buffers[n_buffers].start) {
            errno_exit("mmap");
        }
    }
    
    printf("Mapped %u buffers\n", n_buffers);
}

static void stream_on(int fd) {
    enum v4l2_buf_type type = buf_type;

    for (unsigned int i = 0; i < n_buffers; ++i) {
        struct v4l2_buffer buf;
        struct v4l2_plane planes[FMT_NUM_PLANES];
        
        CLEAR(buf);
        CLEAR(planes);
        buf.type = buf_type;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;

        // 处理多平面格式（MPLANE）
        if (V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE == buf_type) {
            buf.m.planes = planes;
            buf.length = FMT_NUM_PLANES;
        }

        if (-1 == xioctl(fd, VIDIOC_QBUF, &buf)) {
            errno_exit("VIDIOC_QBUF");
        }
    }

    if (-1 == xioctl(fd, VIDIOC_STREAMON, &type)) {
        errno_exit("VIDIOC_STREAMON");
    }
    
    printf("Stream ON\n");
}

static int get_frame(int fd) {
    fd_set fds;
    struct timeval tv;
    int r;

    FD_ZERO(&fds);
    FD_SET(fd, &fds);

    tv.tv_sec = 2;
    tv.tv_usec = 0;

    r = select(fd + 1, &fds, NULL, NULL, &tv);

    if (-1 == r) {
        if (EINTR == errno) {
            return -1;
        }
        errno_exit("select");
    }

    if (0 == r) {
        return -1;  // 超时
    }

    struct v4l2_buffer buf;
    struct v4l2_plane planes[FMT_NUM_PLANES];
    
    CLEAR(buf);
    CLEAR(planes);
    buf.type = buf_type;
    buf.memory = V4L2_MEMORY_MMAP;

    // 处理多平面格式（MPLANE）
    if (V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE == buf_type) {
        buf.m.planes = planes;
        buf.length = FMT_NUM_PLANES;
    }

    if (-1 == xioctl(fd, VIDIOC_DQBUF, &buf)) {
        if (errno == EAGAIN) {
            return -1;
        }
        errno_exit("VIDIOC_DQBUF");
    }

    if (buf.index >= n_buffers) {
        fprintf(stderr, "Buffer index %d >= %u\n", buf.index, n_buffers);
        return -1;
    }

    if (-1 == xioctl(fd, VIDIOC_QBUF, &buf)) {
        errno_exit("VIDIOC_QBUF");
    }

    return buf.index;
}

// ============================================================================
// 全局变量
// ============================================================================

static volatile int running = 1;
static RawEventsSender_t raw_events_sender;
static EventExtractorConfig_t extractor_config;
static EventExtractorStats_t extractor_stats;
static uint32_t global_frame_id = 0;
static uint64_t total_events_sent = 0;
static uint64_t total_bytes_sent = 0;

// ============================================================================
// 信号处理
// ============================================================================

void signal_handler(int signo) {
    if (signo == SIGINT || signo == SIGTERM) {
        printf("\n[Main] Received signal %d, shutting down...\n", signo);
        running = 0;
    }
}

// ============================================================================
// 主处理函数
// ============================================================================

void process_frame_and_send(void) {
    // 分配缓冲区
    EventCD_t *events = (EventCD_t*)malloc(MAX_EVENTS_PER_FRAME * sizeof(EventCD_t));
    
    if (!events) {
        fprintf(stderr, "[Main] Failed to allocate events buffer\n");
        return;
    }
    
    printf("[Main] Processing thread started\n");
    printf("[Main] Target: %s:%d\n", DEST_IP, DEST_PORT);
    printf("[Main] Max events per frame: %u\n", MAX_EVENTS_PER_FRAME);
    printf("[Main] Waiting for V4L2 frames from %s...\n", DVS_DEV_NAME);
    printf("[Main] (If no frames appear, DVS device may not be producing data)\n\n");
    
    uint32_t stats_interval = 100;  // 每100帧输出统计
    
    while (running) {
        // 1. 获取V4L2帧
        int frame_idx = get_frame(dvs_fd);
        if (frame_idx < 0) {
            continue;
        }
        if (frame_idx >= (int)n_buffers) {
            fprintf(stderr, "[Main] Invalid frame index: %d (>= %u)\n", frame_idx, n_buffers);
            continue;
        }
        
        // 成功获取帧
        if (global_frame_id == 0) {
            printf("[Main] ✓ First frame received! DVS device is working.\n");
        }
        
        uint8_t *current_frame = (uint8_t*)dvs_buffers[frame_idx].start;
        uint64_t timestamp_us = evt2_get_timestamp_us();
        
        // 2. 提取事件（不进行EVT2编码）
        uint32_t event_count = event_extract_adaptive(
            current_frame, prev_frame,
            DVS_IMG_WIDTH, DVS_IMG_HEIGHT,
            &extractor_config,
            events, MAX_EVENTS_PER_FRAME,
            timestamp_us,
            &extractor_stats
        );
        
        // 每帧都输出，便于调试
        if (global_frame_id % 10 == 0 || global_frame_id < 5) {
            printf("[Main] Frame %u: Extracted %u events, Threshold=%u\n",
                   global_frame_id, event_count, extractor_stats.last_threshold);
        }
        
        // 注意：方案2不进行坐标缩放，发送原始坐标
        // 接收端可以根据需要进行缩放或处理
        
        // 3. 发送原始事件数组（不编码）
        if (event_count > 0) {
            if (global_frame_id < 5) {
                printf("[Debug] Frame %u: Sending %u raw events to %s:%d\n",
                       global_frame_id, event_count, DEST_IP, DEST_PORT);
            }
            
            int ret = raw_events_send(
                &raw_events_sender,
                global_frame_id,
                timestamp_us,
                DVS_IMG_WIDTH,
                DVS_IMG_HEIGHT,
                events,
                event_count
            );
            
            if (ret == 0) {
                total_events_sent += event_count;
                total_bytes_sent += (sizeof(RawEventsPacketHeader_t) + event_count * sizeof(EventCD_t));
                if (global_frame_id < 5) {
                    printf("[Debug] Frame %u: Sent successfully!\n", global_frame_id);
                }
            } else {
                if (global_frame_id < 5) {
                    printf("[Debug] Frame %u: Send FAILED!\n", global_frame_id);
                }
            }
        } else {
            if (global_frame_id < 5) {
                printf("[Debug] Frame %u: No events, skipping send\n", global_frame_id);
            }
        }
        
        // 4. 输出统计信息
        if (global_frame_id % stats_interval == 0 && global_frame_id > 0) {
            RawEventsNetworkStats_t net_stats;
            raw_events_sender_get_stats(&raw_events_sender, &net_stats);
            
            printf("[Stats] Frame %u: Events=%u, Threshold=%u, "
                   "TotalEvents=%lu, TotalBytes=%lu MB, Success=%.2f%%, AvgEvents/Packet=%.1f\n",
                   global_frame_id, event_count,
                   extractor_stats.last_threshold,
                   total_events_sent, total_bytes_sent / (1024*1024),
                   net_stats.success_rate, net_stats.avg_events_per_packet);
        }
        
next_frame:
        // 5. 更新前一帧
        memcpy(prev_frame, current_frame, DVS_IMG_WIDTH * DVS_IMG_HEIGHT);
        global_frame_id++;
    }
    
    // 清理
    free(events);
    
    printf("[Main] Processing thread stopped\n");
}

// ============================================================================
// 主函数
// ============================================================================

void print_usage(const char* program_name) {
    printf("Usage: %s [OPTIONS]\n", program_name);
    printf("Options:\n");
    printf("  --no-fragment       Disable fragmentation\n");
    printf("  --no-rtp           Disable RTP encapsulation\n");
    printf("  -h, --help         Show this help message\n");
    printf("\n");
    printf("Default: RTP enabled, fragmentation enabled\n");
}

int main(int argc, char *argv[]) {
    printf("========================================\n");
    printf("EVS Raw Events Sender (方案2)\n");
    printf("========================================\n");
    printf("发送原始EventCD数组，不进行EVT2编码\n");
    printf("接收端接收后进行EVT2编码\n");
    printf("========================================\n");
    
    // 解析命令行参数
    int use_rtp = 1;
    int enable_fragmentation = 1;
    
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--no-fragment") == 0) {
            enable_fragmentation = 0;
        } else if (strcmp(argv[i], "--no-rtp") == 0) {
            use_rtp = 0;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            print_usage(argv[0]);
            return -1;
        }
    }
    
    // 注册信号处理
    signal(SIGINT, signal_handler);
    signal(SIGTERM, signal_handler);
    
    // 1. 初始化V4L2设备
    printf("[1/5] Initializing V4L2 device: %s\n", DVS_DEV_NAME);
    dvs_fd = open(DVS_DEV_NAME, O_RDWR, 0);
    if (dvs_fd < 0) {
        perror("Failed to open device");
        return -1;
    }
    
    init_device(dvs_fd, DVS_IMG_WIDTH, DVS_IMG_HEIGHT, DVS_PIXEL_FMT);
    mmap_buffer(dvs_fd);
    stream_on(dvs_fd);
    
    // 2. 分配前一帧缓冲区
    printf("[2/5] Allocating buffers\n");
    prev_frame = (uint8_t*)calloc(DVS_IMG_WIDTH * DVS_IMG_HEIGHT, 1);
    if (!prev_frame) {
        fprintf(stderr, "Failed to allocate prev_frame\n");
        return -1;
    }
    
    // 3. 初始化事件提取器
    printf("[3/5] Initializing event extractor\n");
    event_extractor_init_config(&extractor_config);
    memset(&extractor_stats, 0, sizeof(extractor_stats));
    printf("   - Adaptive mode: %s\n", extractor_config.adaptive_mode ? "enabled" : "disabled");
    printf("   - Threshold range: %u - %u\n",
           extractor_config.adaptive_min_threshold,
           extractor_config.adaptive_max_threshold);
    
    // 4. 初始化网络发送器（原始事件）
    printf("[4/5] Initializing raw events sender\n");
    if (raw_events_sender_init(&raw_events_sender, DEST_IP, DEST_PORT, 
                               use_rtp, enable_fragmentation) < 0) {
        fprintf(stderr, "Failed to initialize raw events sender\n");
        return -1;
    }
    
    printf("[5/5] Ready!\n");
    printf("\n========================================\n");
    printf("Ready! Press Ctrl+C to stop\n");
    printf("========================================\n\n");
    
    // 6. 开始处理
    process_frame_and_send();
    
    // 7. 清理资源
    printf("\n[Main] Cleaning up...\n");
    
    RawEventsNetworkStats_t final_stats;
    raw_events_sender_get_stats(&raw_events_sender, &final_stats);
    
    printf("\n========================================\n");
    printf("Final Statistics:\n");
    printf("========================================\n");
    printf("Total Frames:   %u\n", global_frame_id);
    printf("Total Events:   %lu\n", total_events_sent);
    printf("Total Bytes:    %lu (%.2f MB)\n",
           total_bytes_sent, total_bytes_sent / (1024.0 * 1024.0));
    printf("Avg Events/Frame: %.1f\n",
           global_frame_id > 0 ? (double)total_events_sent / global_frame_id : 0.0);
    printf("Avg Bytes/Frame:  %.1f KB\n",
           global_frame_id > 0 ? (double)total_bytes_sent / global_frame_id / 1024.0 : 0.0);
    printf("Network Success Rate: %.2f%%\n", final_stats.success_rate);
    printf("Avg Events/Packet: %.1f\n", final_stats.avg_events_per_packet);
    printf("========================================\n");
    
    raw_events_sender_close(&raw_events_sender);
    free(prev_frame);
    
    // 停止V4L2
    enum v4l2_buf_type type = buf_type;
    xioctl(dvs_fd, VIDIOC_STREAMOFF, &type);
    
    for (unsigned int i = 0; i < n_buffers; ++i) {
        munmap(dvs_buffers[i].start, dvs_buffers[i].length);
    }
    free(dvs_buffers);
    close(dvs_fd);
    
    printf("\nGoodbye!\n");
    return 0;
}


/**
 * @file evs_evt2_sender.c
 * @brief EVS EVT2发送端 - 从V4L2设备读取数据，提取事件，编码为EVT2并通过网络发送
 * @description 完整的发送端实现，集成V4L2采集、事件提取、EVT2编码和UDP传输
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <signal.h>
#include <sys/time.h>
#include <sys/select.h>

// V4L2相关（复用evsGetdata.c的实现）
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <errno.h>

// EVT2模块
#include "evt2_encoder.h"
#include "event_extractor.h"
#include "evt2_network.h"

// ============================================================================
// 配置参数
// ============================================================================

#define DVS_DEV_NAME "/dev/video1"
#define DVS_IMG_WIDTH 4096
#define DVS_IMG_HEIGHT 512
#define DVS_PIXEL_FMT V4L2_PIX_FMT_SBGGR8

#define DEST_IP "192.168.49.179"  // 目标IP地址（需要修改为实际IP）
#define DEST_PORT 9999            // 目标UDP端口

#define MAX_EVENTS_PER_FRAME (200000)  // 最大事件数/帧
#define BUFFER_COUNT 4                  // V4L2缓冲区数量

// ============================================================================
// V4L2辅助函数（复用evsGetdata.c）
// ============================================================================

struct buffer {
    void   *start;
    size_t  length;
    int     fd;
};

static struct buffer *dvs_buffers = NULL;
static unsigned int n_buffers = 0;
static enum v4l2_buf_type buf_type = V4L2_BUF_TYPE_VIDEO_CAPTURE;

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

    CLEAR(fmt);
    fmt.type = buf_type;
    fmt.fmt.pix_mp.width = width;
    fmt.fmt.pix_mp.height = height;
    fmt.fmt.pix_mp.pixelformat = format;
    
    if (-1 == xioctl(fd, VIDIOC_S_FMT, &fmt))
        errno_exit("VIDIOC_S_FMT");

    printf("V4L2 Format: %dx%d, fmt=0x%X\n", 
           fmt.fmt.pix_mp.width, fmt.fmt.pix_mp.height, fmt.fmt.pix_mp.pixelformat);
}

static struct buffer *mmap_buffer(int fd) {
    struct v4l2_requestbuffers req;

    CLEAR(req);
    req.count = BUFFER_COUNT;
    req.type = buf_type;
    req.memory = V4L2_MEMORY_MMAP;

    if (-1 == xioctl(fd, VIDIOC_REQBUFS, &req)) {
        errno_exit("VIDIOC_REQBUFS");
    }

    if (req.count < 2) {
        fprintf(stderr, "Insufficient buffer memory\n");
        exit(EXIT_FAILURE);
    }

    dvs_buffers = (struct buffer*)calloc(req.count, sizeof(*dvs_buffers));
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

        if (V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE == buf_type) {
            buf.m.planes = planes;
            buf.length = FMT_NUM_PLANES;
        }

        if (-1 == xioctl(fd, VIDIOC_QUERYBUF, &buf))
            errno_exit("VIDIOC_QUERYBUF");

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

        if (MAP_FAILED == dvs_buffers[n_buffers].start)
            errno_exit("mmap");
    }
    
    dvs_buffers->fd = fd;
    printf("Mapped %u buffers\n", n_buffers);
    return dvs_buffers;
}

static int stream_on(int video_fd) {
    unsigned int i;

    for (i = 0; i < n_buffers; ++i) {
        struct v4l2_buffer buf;
        CLEAR(buf);
        buf.type = buf_type;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;

        if (V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE == buf_type) {
            struct v4l2_plane planes[FMT_NUM_PLANES];
            buf.m.planes = planes;
            buf.length = FMT_NUM_PLANES;
        }
        
        if (-1 == xioctl(video_fd, VIDIOC_QBUF, &buf))
            errno_exit("VIDIOC_QBUF");
    }

    enum v4l2_buf_type type = buf_type;
    if (-1 == xioctl(video_fd, VIDIOC_STREAMON, &type))
        errno_exit("VIDIOC_STREAMON");

    printf("Stream ON\n");
    return 0;
}

static int get_frame(int video_fd) {
    fd_set fds;
    struct timeval tv;
    int ret;

    // 使用select实现超时机制
    FD_ZERO(&fds);
    FD_SET(video_fd, &fds);

    // 2秒超时
    tv.tv_sec = 2;
    tv.tv_usec = 0;

    ret = select(video_fd + 1, &fds, NULL, NULL, &tv);

    if (-1 == ret) {
        if (EINTR == errno)
            return -1;
        errno_exit("select");
    }

    if (0 == ret) {
        // 超时（这是正常的，DVS需要画面变化才产生事件）
        static int timeout_count = 0;
        static int last_warning_count = 0;
        timeout_count++;
        
        // 每10次超时（约20秒）输出一次提示，避免日志过多
        if (timeout_count - last_warning_count >= 10) {
            if (timeout_count == 10) {
                // 第一次提示：说明这是正常的等待状态
                fprintf(stderr, "[Info] Waiting for DVS events... (timeout #%d)\n", timeout_count);
                fprintf(stderr, "[Info] DVS camera needs scene changes to generate events.\n");
                fprintf(stderr, "[Info] Try moving objects in front of the camera or changing lighting.\n");
                last_warning_count = timeout_count;
            } else {
                fprintf(stderr, "[Info] Still waiting for events... (timeout #%d, %d seconds elapsed)\n", 
                        timeout_count, timeout_count * 2);
                last_warning_count = timeout_count;
            }
        }
        
        // 如果超时次数过多，可能需要检查设备
        if (timeout_count == 100) {
            fprintf(stderr, "[Warning] No frames received after 200 seconds.\n");
            fprintf(stderr, "[Hint] Check:\n");
            fprintf(stderr, "  1. Is /dev/video1 the correct DVS device?\n");
            fprintf(stderr, "  2. Try: v4l2-ctl --list-devices\n");
            fprintf(stderr, "  3. Try: v4l2-ctl -d /dev/video1 --all\n");
        }
        
        return -1;
    }

    struct v4l2_buffer buf;
    CLEAR(buf);
    buf.type = buf_type;
    buf.memory = V4L2_MEMORY_MMAP;

    if (V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE == buf_type) {
        struct v4l2_plane planes[FMT_NUM_PLANES];
        buf.m.planes = planes;
        buf.length = FMT_NUM_PLANES;
    }

    if (-1 == xioctl(video_fd, VIDIOC_DQBUF, &buf))
        errno_exit("VIDIOC_DQBUF");

    int idx = buf.index;

    if (-1 == xioctl(video_fd, VIDIOC_QBUF, &buf))
        errno_exit("VIDIOC_QBUF");

    return idx;
}

// ============================================================================
// 全局变量
// ============================================================================

static int dvs_fd = -1;
static uint8_t *prev_frame = NULL;
static volatile int running = 1;

static UDPSender_t udp_sender;
static EventTimeEncoder_t time_encoder;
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
    uint8_t *evt2_buffer = (uint8_t*)malloc(MAX_EVENTS_PER_FRAME * 5);  // 预留空间
    
    if (!events || !evt2_buffer) {
        fprintf(stderr, "[Main] Failed to allocate buffers\n");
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
            // 超时或中断，这是正常情况，继续等待
            // get_frame() 函数已经输出了超时警告（每10次一次）
            continue;
        }
        if (frame_idx >= (int)n_buffers) {
            // 真正的错误：索引超出范围
            fprintf(stderr, "[Main] Invalid frame index: %d (>= %u)\n", frame_idx, n_buffers);
            continue;
        }
        
        // 成功获取帧
        if (global_frame_id == 0) {
            printf("[Main] ✓ First frame received! DVS device is working.\n");
        }
        if (global_frame_id < 5) {
            printf("[Debug] Frame %u: Got frame_idx=%d from V4L2\n", global_frame_id, frame_idx);
        }
        
        uint8_t *current_frame = (uint8_t*)dvs_buffers[frame_idx].start;
        uint64_t timestamp_us = evt2_get_timestamp_us();
        
        // 2. 提取事件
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
        
        // 2.5. 坐标缩放（EVT2格式限制：X/Y最大2047，但EVS是4096×512）
        // 将X坐标从4096范围缩放到2048范围（11位）
        // 保存原始坐标用于调试
        static uint32_t orig_x_before_scale = 0, orig_y_before_scale = 0;
        if (global_frame_id < 3 && event_count > 0) {
            orig_x_before_scale = events[0].x;
            orig_y_before_scale = events[0].y;
        }
        
        for (uint32_t i = 0; i < event_count; i++) {
            // X坐标缩放：4096 -> 2047 (保持比例)
            events[i].x = (events[i].x * 2047) / (DVS_IMG_WIDTH - 1);
            // Y坐标保持不变（512 < 2048，无需缩放）
            // events[i].y 保持不变
        }
        
        // 调试输出：前3帧的前5个事件的坐标
        if (global_frame_id < 3 && event_count > 0) {
            printf("[SEND DEBUG] Frame %u: First event coordinates:\n", global_frame_id);
            printf("  Before scale: x=%u, y=%u\n", orig_x_before_scale, orig_y_before_scale);
            printf("  After scale:  x=%u, y=%u\n", events[0].x, events[0].y);
            if (event_count > 1) {
                printf("  Event[1]: x=%u, y=%u\n", events[1].x, events[1].y);
            }
        }
        
        // 3. EVT2编码
        int evt2_size = 0;
        if (event_count > 0) {
            evt2_size = evt2_convert_events(
                events, event_count,
                evt2_buffer, MAX_EVENTS_PER_FRAME * 5,
                &time_encoder
            );
            
            if (evt2_size < 0) {
                fprintf(stderr, "[Main] EVT2 encoding failed for frame %u\n", global_frame_id);
                goto next_frame;
            }
        }
        
        // 4. 网络发送
        if (evt2_size > 0) {
            if (global_frame_id < 5) {
                printf("[Debug] Frame %u: Sending %d bytes (%u events) to %s:%d\n",
                       global_frame_id, evt2_size, event_count, DEST_IP, DEST_PORT);
            }
            
            int ret = udp_send_evt2_packet(
                &udp_sender,
                global_frame_id,
                event_count,
                timestamp_us,
                evt2_buffer,
                evt2_size
            );
            
            if (ret == 0) {
                total_events_sent += event_count;
                total_bytes_sent += evt2_size;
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
        
        // 5. 输出统计信息
        if (global_frame_id % stats_interval == 0 && global_frame_id > 0) {
            NetworkStats_t net_stats;
            udp_sender_get_stats(&udp_sender, &net_stats);
            
            printf("[Stats] Frame %u: Events=%u, EVT2=%d bytes, Threshold=%u, "
                   "TotalEvents=%lu, TotalBytes=%lu MB, Success=%.2f%%\n",
                   global_frame_id, event_count, evt2_size, 
                   extractor_stats.last_threshold,
                   total_events_sent, total_bytes_sent / (1024*1024),
                   net_stats.success_rate);
        }
        
next_frame:
        // 6. 更新前一帧
        memcpy(prev_frame, current_frame, DVS_IMG_WIDTH * DVS_IMG_HEIGHT);
        global_frame_id++;
    }
    
    // 清理
    free(events);
    free(evt2_buffer);
    
    printf("[Main] Processing thread stopped\n");
}

// ============================================================================
// 主函数
// ============================================================================

void print_usage(const char* program_name) {
    printf("Usage: %s [OPTIONS]\n", program_name);
    printf("Options:\n");
    printf("  --no-fragment       Disable fragmentation (send whole packets)\n");
    printf("                      Warning: Large packets may be fragmented by network layer\n");
    printf("  --no-rtp           Disable RTP encapsulation (UDP only)\n");
    printf("  -h, --help         Show this help message\n");
    printf("\n");
    printf("Default: RTP enabled, fragmentation enabled (MTU-safe mode)\n");
}

int main(int argc, char *argv[]) {
    printf("========================================\n");
    printf("EVS EVT2 Sender\n");
    printf("========================================\n");
    
    // 解析命令行参数
    int use_rtp = 1;              // 默认使用RTP
    int enable_fragmentation = 1;  // 默认启用分片
    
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
    
    // 4. 初始化网络发送器
    printf("[4/5] Initializing UDP sender\n");
    if (udp_sender_init(&udp_sender, DEST_IP, DEST_PORT, use_rtp, enable_fragmentation) < 0) {
        fprintf(stderr, "Failed to initialize UDP sender\n");
        return -1;
    }
    
    // 5. 初始化EVT2时间编码器
    printf("[5/5] Initializing EVT2 encoder\n");
    evt2_time_encoder_init(&time_encoder, evt2_get_timestamp_us());
    
    printf("\n========================================\n");
    printf("Ready! Press Ctrl+C to stop\n");
    printf("========================================\n\n");
    
    // 6. 开始处理
    process_frame_and_send();
    
    // 7. 清理资源
    printf("\n[Main] Cleaning up...\n");
    
    NetworkStats_t final_stats;
    udp_sender_get_stats(&udp_sender, &final_stats);
    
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
    printf("========================================\n");
    
    udp_sender_close(&udp_sender);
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


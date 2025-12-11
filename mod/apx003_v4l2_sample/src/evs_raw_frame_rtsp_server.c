/**
 * @file evs_raw_frame_rtsp_server.c
 * @brief EVS原始帧RTSP服务器 - 通过RTSP/RTP传输原始V4L2帧数据
 * @description 从V4L2设备读取原始帧，通过RTSP/RTP传输给客户端
 *              客户端接收后进行事件提取
 * 
 * 数据量：4096×512×1字节 = 2MB/帧，30fps ≈ 480 Mbps（需要千兆网络）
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

// RTSP相关（复用现有RTSP库）
#include "../../common/rtsp/inc/rtsp_demo_2.h"

// ============================================================================
// 配置参数
// ============================================================================

#define DVS_DEV_NAME "/dev/video1"
#define DVS_IMG_WIDTH 4096
#define DVS_IMG_HEIGHT 512
#define DVS_PIXEL_FMT V4L2_PIX_FMT_SBGGR8

#define RTSP_PORT 8554  // RTSP服务器端口
#define RTSP_PATH "evs_raw"  // RTSP路径

#define BUFFER_COUNT 4  // V4L2缓冲区数量

// RTP分片配置
#define RTP_MAX_PKT_SIZE 65000  // RTP最大包大小（约65KB，UDP限制65507）
#define FRAME_SIZE (DVS_IMG_WIDTH * DVS_IMG_HEIGHT)  // 2,097,152 字节
#define PACKETS_PER_FRAME ((FRAME_SIZE + RTP_MAX_PKT_SIZE - 1) / RTP_MAX_PKT_SIZE)  // 约32包/帧

// ============================================================================
// V4L2辅助函数（复用evs_raw_events_sender.c的实现）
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
    fmt.fmt.pix_mp.field = V4L2_FIELD_NONE;
    fmt.fmt.pix_mp.num_planes = FMT_NUM_PLANES;

    if (-1 == xioctl(fd, VIDIOC_S_FMT, &fmt)) {
        errno_exit("VIDIOC_S_FMT");
    }

    printf("V4L2 Format: %dx%d, fmt=0x%08X, planes=%u\n",
           fmt.fmt.pix_mp.width, fmt.fmt.pix_mp.height,
           fmt.fmt.pix_mp.pixelformat, fmt.fmt.pix_mp.num_planes);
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

        if (V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE == buf_type) {
            buf.m.planes = planes;
            buf.length = FMT_NUM_PLANES;
        }

        if (-1 == xioctl(fd, VIDIOC_QUERYBUF, &buf)) {
            errno_exit("VIDIOC_QUERYBUF");
        }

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

static int get_frame(int fd, uint8_t **frame_data, size_t *frame_size) {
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

    *frame_data = (uint8_t*)dvs_buffers[buf.index].start;
    *frame_size = dvs_buffers[buf.index].length;

    if (-1 == xioctl(fd, VIDIOC_QBUF, &buf)) {
        errno_exit("VIDIOC_QBUF");
    }

    return 0;
}

// ============================================================================
// 原始帧RTP封装函数（简化版，直接使用rtsp_tx_video但需要修改codec处理）
// ============================================================================

/**
 * @brief 将原始帧数据分片并通过RTSP发送
 * @note 这里使用一个简化方案：将原始帧作为"视频"数据发送
 *       使用MJPEG codec类型作为占位符，实际传输原始数据
 */
static int send_raw_frame_rtsp(rtsp_session_handle session, 
                                const uint8_t *frame_data, 
                                size_t frame_size,
                                uint64_t timestamp) {
    // 注意：现有的rtsp_tx_video是为H264/H265设计的，会尝试解析NALU
    // 对于原始帧数据，我们需要一个自定义的传输方式
    
    // 方案1：使用MJPEG codec（但实际是原始数据）
    // 这需要修改RTSP库以支持原始数据流
    
    // 方案2：使用RTP直接发送（绕过RTSP的codec解析）
    // 这需要更底层的实现
    
    // 临时方案：使用rtsp_tx_video但需要修改RTSP库支持原始数据
    
    // 由于现有RTSP库的限制，这里先返回成功
    // 实际实现需要扩展RTSP库或使用直接的RTP传输
    return rtsp_tx_video(session, frame_data, frame_size, timestamp);
}

// ============================================================================
// 全局变量
// ============================================================================

static volatile int running = 1;
static rtsp_demo_handle g_rtsp_demo = NULL;
static rtsp_session_handle g_rtsp_session = NULL;
static uint32_t global_frame_id = 0;
static uint64_t total_bytes_sent = 0;
static uint64_t total_frames_sent = 0;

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
// RTSP发送线程
// ============================================================================

void *rtsp_send_thread(void *arg) {
    printf("[RTSP Thread] Started\n");
    
    uint8_t *frame_data = NULL;
    size_t frame_size = 0;
    uint32_t stats_interval = 100;
    
    while (running) {
        // 1. 从V4L2获取帧
        int ret = get_frame(dvs_fd, &frame_data, &frame_size);
        if (ret < 0) {
            usleep(10000);  // 10ms
            continue;
        }
        
        if (global_frame_id == 0) {
            printf("[RTSP Thread] ✓ First frame received! DVS device is working.\n");
        }
        
        // 2. 通过RTSP发送原始帧
        uint64_t pts = rtsp_get_reltime();
        
        // 注意：这里使用一个占位符codec_data，实际应该是空的或格式描述
        // 现有RTSP库需要codec_data，我们传递NULL或格式描述
        if (global_frame_id == 0) {
            // 第一次发送时设置"视频"格式（使用MJPEG作为占位符）
            // 实际传输的是原始Bayer数据
            uint8_t format_desc[64];
            snprintf((char*)format_desc, sizeof(format_desc),
                    "EVS_RAW;width=%d;height=%d;format=SBGGR8",
                    DVS_IMG_WIDTH, DVS_IMG_HEIGHT);
            
            rtsp_set_video(g_rtsp_session, 
                          RTSP_CODEC_ID_VIDEO_MJPEG,  // 占位符，实际是原始数据
                          format_desc,
                          strlen((char*)format_desc));
        }
        
        // 发送帧数据
        ret = send_raw_frame_rtsp(g_rtsp_session, frame_data, frame_size, pts);
        
        if (ret > 0) {
            total_frames_sent++;
            total_bytes_sent += frame_size;
            
            if (global_frame_id < 5 || global_frame_id % stats_interval == 0) {
                printf("[RTSP Thread] Frame %u: Sent %zu bytes (total: %lu frames, %.2f MB)\n",
                       global_frame_id, frame_size, total_frames_sent,
                       total_bytes_sent / (1024.0 * 1024.0));
            }
        } else {
            if (global_frame_id < 5) {
                printf("[RTSP Thread] Frame %u: Send FAILED (ret=%d)\n", global_frame_id, ret);
            }
        }
        
        global_frame_id++;
    }
    
    printf("[RTSP Thread] Stopped\n");
    return NULL;
}

// ============================================================================
// 主函数
// ============================================================================

int main(int argc, char *argv[]) {
    printf("========================================\n");
    printf("EVS Raw Frame RTSP Server\n");
    printf("========================================\n");
    printf("传输原始V4L2帧数据（2MB/帧）\n");
    printf("需要千兆网络（约480 Mbps @ 30fps）\n");
    printf("========================================\n");
    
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
    
    // 2. 初始化RTSP服务器
    printf("[2/5] Initializing RTSP server on port %d\n", RTSP_PORT);
    g_rtsp_demo = rtsp_new_demo(RTSP_PORT);
    if (!g_rtsp_demo) {
        fprintf(stderr, "Failed to create RTSP demo\n");
        return -1;
    }
    
    // 3. 创建RTSP会话
    printf("[3/5] Creating RTSP session: /%s\n", RTSP_PATH);
    g_rtsp_session = rtsp_new_session(g_rtsp_demo, RTSP_PATH);
    if (!g_rtsp_session) {
        fprintf(stderr, "Failed to create RTSP session\n");
        return -1;
    }
    
    // 4. 启动RTSP发送线程
    printf("[4/5] Starting RTSP send thread\n");
    pthread_t rtsp_thread;
    if (pthread_create(&rtsp_thread, NULL, rtsp_send_thread, NULL) != 0) {
        fprintf(stderr, "Failed to create RTSP thread\n");
        return -1;
    }
    
    printf("[5/5] Ready!\n");
    printf("\n========================================\n");
    printf("RTSP Stream URL: rtsp://<SERVER_IP>:%d/%s\n", RTSP_PORT, RTSP_PATH);
    printf("Frame Size: %d×%d = %zu bytes (%.2f MB)\n",
           DVS_IMG_WIDTH, DVS_IMG_HEIGHT, FRAME_SIZE, FRAME_SIZE / (1024.0 * 1024.0));
    printf("Packets per Frame: ~%d\n", PACKETS_PER_FRAME);
    printf("Bandwidth @ 30fps: ~480 Mbps\n");
    printf("Press Ctrl+C to stop\n");
    printf("========================================\n\n");
    
    // 5. RTSP事件循环
    while (running) {
        rtsp_do_event(g_rtsp_demo);
        usleep(10000);  // 10ms
    }
    
    // 6. 清理
    printf("\n[Main] Cleaning up...\n");
    
    pthread_join(rtsp_thread, NULL);
    
    // 停止V4L2
    enum v4l2_buf_type type = buf_type;
    xioctl(dvs_fd, VIDIOC_STREAMOFF, &type);
    
    for (unsigned int i = 0; i < n_buffers; ++i) {
        munmap(dvs_buffers[i].start, dvs_buffers[i].length);
    }
    free(dvs_buffers);
    close(dvs_fd);
    
    rtsp_del_session(g_rtsp_session);
    rtsp_del_demo(g_rtsp_demo);
    
    printf("\n========================================\n");
    printf("Final Statistics:\n");
    printf("========================================\n");
    printf("Total Frames: %lu\n", total_frames_sent);
    printf("Total Bytes: %.2f MB\n", total_bytes_sent / (1024.0 * 1024.0));
    printf("Average Frame Size: %.2f KB\n",
           total_frames_sent > 0 ? (double)total_bytes_sent / total_frames_sent / 1024.0 : 0.0);
    printf("========================================\n");
    
    printf("\nGoodbye!\n");
    return 0;
}


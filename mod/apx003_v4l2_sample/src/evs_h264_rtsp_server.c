/**
 * @file evs_h264_rtsp_server.c
 * @brief EVS H264 RTSP服务器 - 从V4L2采集，VENC编码，RTSP传输
 * @description 基于evsGetdata.c的V4L2采集，集成VENC硬件编码和RTSP传输
 * 
 * 数据流程：
 *   V4L2采集(Bayer) → Bayer→YUV转换 → VENC硬件编码(H264) → RTSP传输
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <signal.h>
#include <sys/time.h>
#include <errno.h>

// V4L2相关（直接实现，不依赖evsGetdata.c）
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <sys/select.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <arpa/inet.h>

// V4L2缓冲区结构
struct buffer {
    void   *start;
    size_t  length;
    int     fd;
};

// MPI/VENC相关
#include "../../mpp/rk3588/inc/rksdk/rk_defines.h"
#include "../../mpp/rk3588/inc/rksdk/rk_debug.h"
#include "../../mpp/rk3588/inc/rksdk/rk_mpi_sys.h"
#include "../../mpp/rk3588/inc/rksdk/rk_mpi_mb.h"
#include "../../mpp/rk3588/inc/rksdk/rk_mpi_venc.h"
#include "../../mpp/rk3588/inc/rksdk/rk_comm_video.h"
#include "../../mpp/rk3588/inc/rksdk/rk_comm_venc.h"
#include "../../mpp/rk3588/inc/rksdk/rk_common.h"
#include "../../mpp/rk3588/inc/common/test_common.h"
#include "../../mpp/rk3588/inc/common/test_comm_utils.h"
#include "../../mpp/rk3588/inc/rksdk/rk_mpi_cal.h"

// RTSP相关
#include "rtsp_demo_2.h"

// Bayer转换
#include "bayer_to_yuv.h"

// ============================================================================
// 配置参数
// ============================================================================

#define DVS_DEV_NAME   "/dev/video1"
#define DVS_IMG_WIDTH  4096
#define DVS_IMG_HEIGHT 512
#define DVS_PIXEL_FMT  V4L2_PIX_FMT_SBGGR8
#define BUFFER_COUNT   4

// VENC配置
#define VENC_CHN_ID    0
#define VENC_BITRATE   30000000  // 30 Mbps（高质量，适合事件提取）
#define VENC_FPS       30
#define VENC_GOP       30
#define VENC_STREAM_BUF_CNT 6

// RTSP配置
#define RTSP_PORT      8554
#define RTSP_PATH      "/evs_h264"

// MB Pool配置
#define MB_POOL_CNT    4
#define YUV420_SIZE    (DVS_IMG_WIDTH * DVS_IMG_HEIGHT * 3 / 2)  // YUV420SP

// ============================================================================
// V4L2辅助函数（复用evsGetdata.c的实现逻辑）
// ============================================================================

static struct buffer *g_dvs_buffers = NULL;
static unsigned int g_n_buffers = 0;
static enum v4l2_buf_type g_buf_type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
static int g_dvs_fd = -1;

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
        g_buf_type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    else if (cap.capabilities & V4L2_CAP_VIDEO_CAPTURE_MPLANE)
        g_buf_type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;

    CLEAR(fmt);
    fmt.type = g_buf_type;
    fmt.fmt.pix_mp.width = width;
    fmt.fmt.pix_mp.height = height;
    fmt.fmt.pix_mp.pixelformat = format;
    fmt.fmt.pix_mp.field = V4L2_FIELD_NONE;
    fmt.fmt.pix_mp.num_planes = FMT_NUM_PLANES;

    if (-1 == xioctl(fd, VIDIOC_S_FMT, &fmt)) {
        errno_exit("VIDIOC_S_FMT");
    }

    RK_LOGI("V4L2 Format: %dx%d, fmt=0x%08X, planes=%u",
           fmt.fmt.pix_mp.width, fmt.fmt.pix_mp.height,
           fmt.fmt.pix_mp.pixelformat, fmt.fmt.pix_mp.num_planes);
}

static void mmap_buffer(int fd) {
    struct v4l2_requestbuffers req;

    CLEAR(req);
    req.count = BUFFER_COUNT;
    req.type = g_buf_type;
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

    g_dvs_buffers = calloc(req.count, sizeof(*g_dvs_buffers));
    if (!g_dvs_buffers) {
        fprintf(stderr, "Out of memory\n");
        exit(EXIT_FAILURE);
    }

    for (g_n_buffers = 0; g_n_buffers < req.count; ++g_n_buffers) {
        struct v4l2_buffer buf;
        struct v4l2_plane planes[FMT_NUM_PLANES];
        
        CLEAR(buf);
        CLEAR(planes);

        buf.type = g_buf_type;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = g_n_buffers;

        if (V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE == g_buf_type) {
            buf.m.planes = planes;
            buf.length = FMT_NUM_PLANES;
        }

        if (-1 == xioctl(fd, VIDIOC_QUERYBUF, &buf)) {
            errno_exit("VIDIOC_QUERYBUF");
        }

        if (V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE == g_buf_type) {
            g_dvs_buffers[g_n_buffers].length = buf.m.planes[0].length;
            g_dvs_buffers[g_n_buffers].start =
                mmap(NULL, buf.m.planes[0].length,
                     PROT_READ | PROT_WRITE, MAP_SHARED,
                     fd, buf.m.planes[0].m.mem_offset);
        } else {
            g_dvs_buffers[g_n_buffers].length = buf.length;
            g_dvs_buffers[g_n_buffers].start =
                mmap(NULL, buf.length,
                     PROT_READ | PROT_WRITE, MAP_SHARED,
                     fd, buf.m.offset);
        }

        if (MAP_FAILED == g_dvs_buffers[g_n_buffers].start) {
            errno_exit("mmap");
        }
    }

    RK_LOGI("Mapped %u V4L2 buffers", g_n_buffers);
}

static void stream_on(int fd) {
    enum v4l2_buf_type type = g_buf_type;

    for (unsigned int i = 0; i < g_n_buffers; ++i) {
        struct v4l2_buffer buf;
        struct v4l2_plane planes[FMT_NUM_PLANES];
        
        CLEAR(buf);
        CLEAR(planes);
        buf.type = g_buf_type;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;

        if (V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE == g_buf_type) {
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

    RK_LOGI("V4L2 stream ON");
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
    buf.type = g_buf_type;
    buf.memory = V4L2_MEMORY_MMAP;

    if (V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE == g_buf_type) {
        buf.m.planes = planes;
        buf.length = FMT_NUM_PLANES;
    }

    if (-1 == xioctl(fd, VIDIOC_DQBUF, &buf)) {
        if (errno == EAGAIN) {
            return -1;
        }
        errno_exit("VIDIOC_DQBUF");
    }

    if (buf.index >= g_n_buffers) {
        fprintf(stderr, "Buffer index %d >= %u\n", buf.index, g_n_buffers);
        return -1;
    }

    *frame_data = (uint8_t*)g_dvs_buffers[buf.index].start;
    *frame_size = g_dvs_buffers[buf.index].length;

    if (-1 == xioctl(fd, VIDIOC_QBUF, &buf)) {
        errno_exit("VIDIOC_QBUF");
    }

    return 0;
}

static void stream_off(int fd) {
    enum v4l2_buf_type type = g_buf_type;
    if (-1 == xioctl(fd, VIDIOC_STREAMOFF, &type)) {
        errno_exit("VIDIOC_STREAMOFF");
    }
}

static void cleanup_v4l2(void) {
    if (g_dvs_buffers) {
        stream_off(g_dvs_fd);
        for (unsigned int i = 0; i < g_n_buffers; ++i) {
            munmap(g_dvs_buffers[i].start, g_dvs_buffers[i].length);
        }
        free(g_dvs_buffers);
        g_dvs_buffers = NULL;
    }
    if (g_dvs_fd >= 0) {
        close(g_dvs_fd);
        g_dvs_fd = -1;
    }
}

// ============================================================================
// VENC配置结构
// ============================================================================

typedef struct {
    RK_S32 s32ChnId;
    VENC_CHN_ATTR_S stChnAttr;
} VENC_CFG_S;

// ============================================================================
// 全局变量
// ============================================================================

static RK_BOOL g_running = RK_TRUE;
static VENC_CFG_S g_vencCfg;
static rtsp_demo_handle g_rtspDemo = NULL;
static rtsp_session_handle g_rtspSession = NULL;
static pthread_mutex_t g_rtspLock = PTHREAD_MUTEX_INITIALIZER;
static MB_POOL g_mbPool = MB_INVALID_POOLID;
static uint8_t *g_yuv420_buffer = NULL;
static uint64_t g_frame_id = 0;

// 统计信息
typedef struct {
    uint64_t total_frames;
    uint64_t total_bytes;
    uint64_t encoded_frames;
    uint64_t rtsp_sent_frames;
    uint64_t error_count;
} Stats_t;

static Stats_t g_stats = {0};

// ============================================================================
// 信号处理
// ============================================================================

static void sigterm_handler(int sig) {
    g_running = RK_FALSE;
    RK_LOGI("Received signal %d, shutting down...", sig);
}

// ============================================================================
// MB Pool管理
// ============================================================================

static MB_POOL create_yuv_mb_pool(RK_U32 width, RK_U32 height, RK_U32 count) {
    PIC_BUF_ATTR_S stPicBufAttr;
    MB_PIC_CAL_S stMbPicCalResult;
    MB_POOL_CONFIG_S stMbPoolCfg;
    RK_S32 s32Ret;
    
    stPicBufAttr.u32Width = width;
    stPicBufAttr.u32Height = height;
    stPicBufAttr.enPixelFormat = RK_FMT_YUV420SP;
    stPicBufAttr.enCompMode = COMPRESS_MODE_NONE;
    
    s32Ret = RK_MPI_CAL_COMM_GetPicBufferSize(&stPicBufAttr, &stMbPicCalResult);
    if (s32Ret != RK_SUCCESS) {
        RK_LOGE("RK_MPI_CAL_COMM_GetPicBufferSize failed: 0x%x", s32Ret);
        return MB_INVALID_POOLID;
    }
    
    memset(&stMbPoolCfg, 0, sizeof(stMbPoolCfg));
    stMbPoolCfg.u64MBSize = stMbPicCalResult.u32MBSize;
    stMbPoolCfg.u32MBCnt = count;
    stMbPoolCfg.enAllocType = MB_ALLOC_TYPE_DMA;
    stMbPoolCfg.bPreAlloc = RK_TRUE;
    
    MB_POOL mbPool = RK_MPI_MB_CreatePool(&stMbPoolCfg);
    if (mbPool == MB_INVALID_POOLID) {
        RK_LOGE("RK_MPI_MB_CreatePool failed");
        return MB_INVALID_POOLID;
    }
    
    RK_LOGI("MB Pool created: %u buffers, size=%llu bytes each", count, stMbPoolCfg.u64MBSize);
    return mbPool;
}

// ============================================================================
// VENC管理（复用aps_rtsp_server.c，修改尺寸）
// ============================================================================

static RK_S32 create_venc(VENC_CFG_S *pCfg) {
    RK_S32 s32Ret = RK_SUCCESS;
    
    memset(&pCfg->stChnAttr, 0, sizeof(VENC_CHN_ATTR_S));
    
    // 编码器属性
    pCfg->stChnAttr.stVencAttr.enType = RK_VIDEO_ID_AVC;  // H264
    pCfg->stChnAttr.stVencAttr.enPixelFormat = RK_FMT_YUV420SP;
    pCfg->stChnAttr.stVencAttr.u32PicWidth = DVS_IMG_WIDTH;
    pCfg->stChnAttr.stVencAttr.u32PicHeight = DVS_IMG_HEIGHT;
    pCfg->stChnAttr.stVencAttr.u32VirWidth = DVS_IMG_WIDTH;
    pCfg->stChnAttr.stVencAttr.u32VirHeight = DVS_IMG_HEIGHT;
    pCfg->stChnAttr.stVencAttr.u32StreamBufCnt = VENC_STREAM_BUF_CNT;
    pCfg->stChnAttr.stVencAttr.u32BufSize = DVS_IMG_WIDTH * DVS_IMG_HEIGHT;
    pCfg->stChnAttr.stVencAttr.u32Profile = H264E_PROFILE_MAIN;
    
    // 码率控制
    pCfg->stChnAttr.stRcAttr.enRcMode = VENC_RC_MODE_H264CBR;
    pCfg->stChnAttr.stRcAttr.stH264Cbr.u32Gop = VENC_GOP;
    pCfg->stChnAttr.stRcAttr.stH264Cbr.u32BitRate = VENC_BITRATE;
    pCfg->stChnAttr.stRcAttr.stH264Cbr.fr32DstFrameRateDen = 1;
    pCfg->stChnAttr.stRcAttr.stH264Cbr.fr32DstFrameRateNum = VENC_FPS;
    
    // 创建编码通道
    s32Ret = RK_MPI_VENC_CreateChn(pCfg->s32ChnId, &pCfg->stChnAttr);
    if (s32Ret != RK_SUCCESS) {
        RK_LOGE("RK_MPI_VENC_CreateChn failed: 0x%x", s32Ret);
        return s32Ret;
    }
    
    RK_LOGI("VENC created: Chn=%d, %dx%d, BitRate=%d, FPS=%d",
            pCfg->s32ChnId, DVS_IMG_WIDTH, DVS_IMG_HEIGHT,
            VENC_BITRATE, VENC_FPS);
    
    return RK_SUCCESS;
}

static RK_S32 destroy_venc(VENC_CFG_S *pCfg) {
    RK_MPI_VENC_StopRecvFrame(pCfg->s32ChnId);
    RK_MPI_VENC_DestroyChn(pCfg->s32ChnId);
    return RK_SUCCESS;
}

// ============================================================================
// VENC编码线程
// ============================================================================

static RK_S32 send_frame_to_venc(const uint8_t *yuv420_data, uint64_t frame_id) {
    RK_S32 s32Ret;
    
    // 1. 分配MB
    MB_BLK mbBlk = RK_MPI_MB_GetMB(g_mbPool, YUV420_SIZE, RK_TRUE);
    if (mbBlk == NULL) {
        RK_LOGE("RK_MPI_MB_GetMB failed, frame=%llu", frame_id);
        return RK_FAILURE;
    }
    
    // 2. 复制YUV420数据到MB
    uint8_t *pMbVirAddr = RK_MPI_MB_Handle2VirAddr(mbBlk);
    if (pMbVirAddr == NULL) {
        RK_LOGE("RK_MPI_MB_Handle2VirAddr failed, frame=%llu", frame_id);
        RK_MPI_MB_ReleaseMB(mbBlk);
        return RK_FAILURE;
    }
    
    memcpy(pMbVirAddr, yuv420_data, YUV420_SIZE);
    RK_MPI_SYS_MmzFlushCache(mbBlk, RK_FALSE);
    
    // 3. 构造VIDEO_FRAME_INFO_S
    VIDEO_FRAME_INFO_S stFrame;
    memset(&stFrame, 0, sizeof(stFrame));
    stFrame.stVFrame.pMbBlk = mbBlk;
    stFrame.stVFrame.u32Width = DVS_IMG_WIDTH;
    stFrame.stVFrame.u32Height = DVS_IMG_HEIGHT;
    stFrame.stVFrame.u32VirWidth = DVS_IMG_WIDTH;
    stFrame.stVFrame.u32VirHeight = DVS_IMG_HEIGHT;
    stFrame.stVFrame.enPixelFormat = RK_FMT_YUV420SP;
    stFrame.stVFrame.enCompressMode = COMPRESS_MODE_NONE;
    stFrame.stVFrame.u64PTS = frame_id * 33333;  // 固定间隔PTS（30fps）
    stFrame.stVFrame.u64PrivateData = frame_id;
    
    // 4. 发送到VENC
    s32Ret = RK_MPI_VENC_SendFrame(VENC_CHN_ID, &stFrame, 1000);
    if (s32Ret != RK_SUCCESS) {
        RK_LOGE("RK_MPI_VENC_SendFrame failed: 0x%x, frame=%llu", s32Ret, frame_id);
        RK_MPI_MB_ReleaseMB(mbBlk);
        return RK_FAILURE;
    }
    
    // 5. 释放MB（VENC内部会复制数据）
    RK_MPI_MB_ReleaseMB(mbBlk);
    
    g_stats.encoded_frames++;
    
    return RK_SUCCESS;
}

// ============================================================================
// RTSP发送线程
// ============================================================================

static void *rtsp_send_thread(void *arg) {
    RK_S32 s32Ret;
    VENC_STREAM_S stStream;
    VENC_PACK_S *pstPack = NULL;
    uint8_t sps_buf[256];
    uint8_t pps_buf[256];
    uint8_t sps_pps[512];
    int sps_len = 0;
    int pps_len = 0;
    int sps_pps_len = 0;
    RK_BOOL got_sps = RK_FALSE;
    RK_BOOL got_pps = RK_FALSE;
    RK_U64 u64Pts = 0;
    int empty_cnt = 0;
    
    RK_LOGI("RTSP send thread started");
    
    // 分配VENC_PACK_S内存
    pstPack = (VENC_PACK_S *)malloc(sizeof(VENC_PACK_S));
    if (pstPack == NULL) {
        RK_LOGE("Failed to allocate memory for VENC_PACK_S");
        return NULL;
    }
    
    while (g_running) {
        // 获取编码流
        memset(&stStream, 0, sizeof(VENC_STREAM_S));
        stStream.pstPack = pstPack;
        s32Ret = RK_MPI_VENC_GetStream(VENC_CHN_ID, &stStream, 100);
        
        if (s32Ret != RK_SUCCESS) {
            if ((RK_U32)s32Ret == 0xA0048006 || s32Ret == RK_ERR_VENC_BUF_EMPTY) {
                empty_cnt++;
                usleep(10000);  // 10ms
                continue;
            }
            RK_LOGE("RK_MPI_VENC_GetStream failed: 0x%x", s32Ret);
            continue;
        }
        
        empty_cnt = 0;
        
        if (stStream.u32PackCount == 0 || stStream.pstPack == NULL) {
            RK_LOGE("Invalid VENC stream");
            RK_MPI_VENC_ReleaseStream(VENC_CHN_ID, &stStream);
            continue;
        }
        
        // 处理每个NALU包
        for (RK_U32 i = 0; i < stStream.u32PackCount; i++) {
            VENC_PACK_S *pPack = &stStream.pstPack[i];
            RK_U8 *pStreamData = (RK_U8 *)RK_MPI_MB_Handle2VirAddr(pPack->pMbBlk);
            
            if (pStreamData == NULL) {
                RK_LOGE("RK_MPI_MB_Handle2VirAddr failed");
                continue;
            }
            
            // 提取SPS/PPS - 增强版本：从IDR帧中提取（某些编码器会将SPS/PPS内嵌在IDR帧中）
            if (!got_sps && (pPack->DataType.enH264EType == H264E_NALU_IDRSLICE || 
                             pPack->DataType.enH264EType == H264E_NALU_SPS)) {
                // 扫描数据中的NALU起始码，提取SPS/PPS
                RK_U8 *pData = pStreamData + pPack->u32Offset;
                RK_U32 dataLen = pPack->u32Len;
                
                // 扫描NAL单元（以 00 00 00 01 或 00 00 01 分隔）
                for (RK_U32 pos = 0; pos < dataLen - 4; pos++) {
                    // 查找起始码 00 00 00 01
                    if (pData[pos] == 0 && pData[pos+1] == 0 && pData[pos+2] == 0 && pData[pos+3] == 1) {
                        RK_U32 naluStart = pos + 4;
                        if (naluStart >= dataLen) continue;
                        
                        // 读取NALU类型（第一个字节的低5位）
                        RK_U8 naluType = pData[naluStart] & 0x1F;
                        
                        // 查找下一个起始码来确定NALU长度
                        RK_U32 naluEnd = dataLen;
                        for (RK_U32 nextPos = naluStart + 1; nextPos < dataLen - 3; nextPos++) {
                            if (pData[nextPos] == 0 && pData[nextPos+1] == 0 && 
                                (pData[nextPos+2] == 1 || (pData[nextPos+2] == 0 && pData[nextPos+3] == 1))) {
                                naluEnd = nextPos;
                                break;
                            }
                        }
                        
                        RK_U32 naluLen = naluEnd - naluStart;
                        
                        // 提取SPS (type=7) - 包含起始码
                        if (naluType == 7 && !got_sps) {
                            RK_U32 totalLen = 4 + naluLen;  // 起始码(4字节) + NALU数据
                            if (totalLen < sizeof(sps_buf)) {
                                memcpy(sps_buf, &pData[pos], totalLen);
                                sps_len = totalLen;
                                got_sps = RK_TRUE;
                                RK_LOGI("Got SPS from IDR frame, len=%d (with startcode)", sps_len);
                            }
                        }
                        // 提取PPS (type=8) - 包含起始码
                        else if (naluType == 8 && !got_pps) {
                            RK_U32 totalLen = 4 + naluLen;
                            if (totalLen < sizeof(pps_buf)) {
                                memcpy(pps_buf, &pData[pos], totalLen);
                                pps_len = totalLen;
                                got_pps = RK_TRUE;
                                RK_LOGI("Got PPS from IDR frame, len=%d (with startcode)", pps_len);
                            }
                        }
                        
                        pos = naluEnd - 1;  // 跳到下一个NALU
                    }
                }
            }
            
            // 原有的SPS/PPS提取逻辑（作为fallback）
            if (!got_sps && pPack->DataType.enH264EType == H264E_NALU_SPS) {
                if (pPack->u32Len < sizeof(sps_buf)) {
                    memcpy(sps_buf, pStreamData + pPack->u32Offset, pPack->u32Len);
                    sps_len = pPack->u32Len;
                    got_sps = RK_TRUE;
                    RK_LOGI("Got SPS, len=%d", sps_len);
                }
            }

            if (!got_pps && pPack->DataType.enH264EType == H264E_NALU_PPS) {
                if (pPack->u32Len < sizeof(pps_buf)) {
                    memcpy(pps_buf, pStreamData + pPack->u32Offset, pPack->u32Len);
                    pps_len = pPack->u32Len;
                    got_pps = RK_TRUE;
                    RK_LOGI("Got PPS, len=%d", pps_len);
                }
            }
            
            // 设置RTSP视频参数
            if (got_sps && got_pps && sps_pps_len == 0) {
                if (sps_len + pps_len < sizeof(sps_pps)) {
                    memcpy(sps_pps, sps_buf, sps_len);
                    memcpy(sps_pps + sps_len, pps_buf, pps_len);
                    sps_pps_len = sps_len + pps_len;
                    
                    pthread_mutex_lock(&g_rtspLock);
                    s32Ret = rtsp_set_video(g_rtspSession,
                                          RTSP_CODEC_ID_VIDEO_H264,
                                          sps_pps,
                                          sps_pps_len);
                    pthread_mutex_unlock(&g_rtspLock);
                    
                    if (s32Ret == 0) {
                        RK_LOGI("RTSP video codec set successfully, SPS+PPS len=%d", sps_pps_len);
                    } else {
                        RK_LOGE("rtsp_set_video failed: ret=%d", s32Ret);
                    }
                }
            }
            
            // 发送到RTSP（所有类型的数据，包括SPS/PPS）
            if (got_sps && got_pps) {
                u64Pts = rtsp_get_reltime();
                pthread_mutex_lock(&g_rtspLock);
                s32Ret = rtsp_tx_video(g_rtspSession,
                                     pStreamData + pPack->u32Offset,
                                     pPack->u32Len,
                                     u64Pts);
                pthread_mutex_unlock(&g_rtspLock);
                
                // rtsp_tx_video成功时返回发送的字节数（>0），失败时返回<=0
                if (s32Ret > 0) {
                    g_stats.rtsp_sent_frames++;
                    g_stats.total_bytes += s32Ret;
                } else {
                    g_stats.error_count++;
                    if (g_stats.error_count <= 10) {
                        RK_LOGE("rtsp_tx_video failed: ret=%d, type=%d, len=%u, pts=%llu",
                                s32Ret, pPack->DataType.enH264EType, pPack->u32Len, u64Pts);
                    }
                }
            }
        }
        
        // 释放流
        s32Ret = RK_MPI_VENC_ReleaseStream(VENC_CHN_ID, &stStream);
        if (s32Ret != RK_SUCCESS) {
            RK_LOGE("RK_MPI_VENC_ReleaseStream failed, ret: 0x%x", s32Ret);
        }
        
        // 定期报告性能统计信息
        static RK_U64 u64LastReportTime = 0;
        RK_U64 u64NowTime = TEST_COMM_GetNowUs();
        if (u64LastReportTime == 0) {
            u64LastReportTime = u64NowTime;
        }
        
        if (u64NowTime - u64LastReportTime > 5000000) {  // 5秒
            double dFps = g_stats.rtsp_sent_frames * 1000000.0 / (u64NowTime - u64LastReportTime + 1);
            double dBitrate = g_stats.total_bytes * 8.0 / 1000000.0 / 
                            ((u64NowTime - u64LastReportTime) / 1000000.0 + 0.001);
            
            RK_LOGI("RTSP Stats: Frames=%llu, Bytes=%.2f MB, Errors=%llu, "
                    "FPS=%.1f, Bitrate=%.1f Mbps",
                    g_stats.rtsp_sent_frames,
                    g_stats.total_bytes / (1024.0 * 1024.0),
                    g_stats.error_count,
                    dFps,
                    dBitrate);
            
            u64LastReportTime = u64NowTime;
        }
    }
    
    free(pstPack);
    RK_LOGI("RTSP send thread stopped");
    return NULL;
}

// ============================================================================
// 主编码线程
// ============================================================================

static void *venc_encode_thread(void *arg) {
    RK_LOGI("VENC encode thread started");
    
    uint8_t *frame_data = NULL;
    size_t frame_size = 0;
    
    while (g_running) {
        // 1. 从V4L2获取Bayer帧
        int ret = get_frame(g_dvs_fd, &frame_data, &frame_size);
        if (ret < 0) {
            usleep(10000);  // 10ms
            continue;
        }
        
        if (g_frame_id == 0) {
            RK_LOGI("First frame received! DVS device is working.");
        }
        
        // 2. Bayer → YUV420转换
        ret = bayer_to_yuv420sp(frame_data, g_yuv420_buffer,
                               DVS_IMG_WIDTH, DVS_IMG_HEIGHT);
        if (ret != 0) {
            RK_LOGE("bayer_to_yuv420sp failed, frame=%llu", g_frame_id);
            g_frame_id++;
            continue;
        }
        
        // 3. 发送到VENC
        ret = send_frame_to_venc(g_yuv420_buffer, g_frame_id);
        if (ret == RK_SUCCESS) {
            g_stats.total_frames++;
            if (g_frame_id % 100 == 0) {
                RK_LOGI("Frame %llu: Sent to VENC", g_frame_id);
            }
        } else {
            g_stats.error_count++;
        }
        
        g_frame_id++;
    }
    
    RK_LOGI("VENC encode thread stopped");
    return NULL;
}

// ============================================================================
// 主函数
// ============================================================================

int main(int argc, char *argv[]) {
    RK_S32 s32Ret;
    
    printf("========================================\n");
    printf("EVS H264 RTSP Server\n");
    printf("========================================\n");
    printf("V4L2采集 → Bayer→YUV转换 → VENC编码 → RTSP传输\n");
    printf("========================================\n");
    
    // 注册信号处理
    signal(SIGINT, sigterm_handler);
    signal(SIGTERM, sigterm_handler);
    
    // 1. 初始化V4L2设备
    printf("[1/6] Initializing V4L2 device: %s\n", DVS_DEV_NAME);
    g_dvs_fd = open(DVS_DEV_NAME, O_RDWR, 0);
    if (g_dvs_fd < 0) {
        perror("Failed to open V4L2 device");
        return -1;
    }
    
    init_device(g_dvs_fd, DVS_IMG_WIDTH, DVS_IMG_HEIGHT, DVS_PIXEL_FMT);
    mmap_buffer(g_dvs_fd);
    stream_on(g_dvs_fd);
    RK_LOGI("V4L2 device initialized");
    
    // 2. 初始化MPI系统
    printf("[2/6] Initializing MPI system...\n");
    s32Ret = RK_MPI_SYS_Init();
    if (s32Ret != RK_SUCCESS) {
        RK_LOGE("RK_MPI_SYS_Init failed: 0x%x", s32Ret);
        return -1;
    }
    RK_LOGI("MPI system initialized");
    
    // 3. 创建MB Pool
    printf("[3/6] Creating MB pool...\n");
    g_mbPool = create_yuv_mb_pool(DVS_IMG_WIDTH, DVS_IMG_HEIGHT, MB_POOL_CNT);
    if (g_mbPool == MB_INVALID_POOLID) {
        RK_LOGE("create_yuv_mb_pool failed");
        return -1;
    }
    RK_LOGI("MB pool created successfully");
    
    // 分配YUV420转换缓冲区
    g_yuv420_buffer = (uint8_t*)malloc(YUV420_SIZE);
    if (!g_yuv420_buffer) {
        RK_LOGE("Failed to allocate YUV420 buffer");
        return -1;
    }
    
    // 4. 创建VENC通道
    printf("[4/6] Creating VENC channel...\n");
    memset(&g_vencCfg, 0, sizeof(VENC_CFG_S));
    g_vencCfg.s32ChnId = VENC_CHN_ID;
    s32Ret = create_venc(&g_vencCfg);
    if (s32Ret != RK_SUCCESS) {
        RK_LOGE("create_venc failed");
        return -1;
    }
    
    // 启动VENC接收
    VENC_RECV_PIC_PARAM_S stRecvParam;
    memset(&stRecvParam, 0, sizeof(stRecvParam));
    stRecvParam.s32RecvPicNum = 0;  // 0表示无限接收
    s32Ret = RK_MPI_VENC_StartRecvFrame(VENC_CHN_ID, &stRecvParam);
    if (s32Ret != RK_SUCCESS) {
        RK_LOGE("RK_MPI_VENC_StartRecvFrame failed: 0x%x", s32Ret);
        return -1;
    }
    RK_LOGI("VENC started receiving frames");
    
    // 请求第一个IDR帧
    RK_MPI_VENC_RequestIDR(VENC_CHN_ID, RK_TRUE);
    
    // 5. 初始化RTSP服务器
    printf("[5/6] Initializing RTSP server on port %d...\n", RTSP_PORT);
    g_rtspDemo = rtsp_new_demo(RTSP_PORT);
    if (!g_rtspDemo) {
        RK_LOGE("rtsp_new_demo failed");
        return -1;
    }
    
    g_rtspSession = rtsp_new_session(g_rtspDemo, RTSP_PATH);
    if (!g_rtspSession) {
        RK_LOGE("rtsp_new_session failed");
        return -1;
    }
    RK_LOGI("RTSP server initialized: rtsp://<SERVER_IP>:%d%s", RTSP_PORT, RTSP_PATH);
    
    // 6. 启动线程
    printf("[6/6] Starting threads...\n");
    pthread_t venc_thread, rtsp_thread;
    
    if (pthread_create(&venc_thread, NULL, venc_encode_thread, NULL) != 0) {
        RK_LOGE("Failed to create VENC encode thread");
        return -1;
    }
    
    if (pthread_create(&rtsp_thread, NULL, rtsp_send_thread, NULL) != 0) {
        RK_LOGE("Failed to create RTSP send thread");
        return -1;
    }
    
    // 获取本机IP地址
    char server_ip[64] = "0.0.0.0";
    struct ifaddrs *ifaddrs_ptr, *ifa;
    if (getifaddrs(&ifaddrs_ptr) == 0) {
        for (ifa = ifaddrs_ptr; ifa != NULL; ifa = ifa->ifa_next) {
            if (ifa->ifa_addr == NULL) continue;
            if (ifa->ifa_addr->sa_family == AF_INET) {
                struct sockaddr_in *sa = (struct sockaddr_in *)ifa->ifa_addr;
                const char *ip = inet_ntoa(sa->sin_addr);
                // 跳过回环地址，优先使用非127.0.0.1的IP
                if (strcmp(ip, "127.0.0.1") != 0) {
                    strncpy(server_ip, ip, sizeof(server_ip) - 1);
                    // 优先使用eth0或wlan0等主要网络接口
                    if (strncmp(ifa->ifa_name, "eth", 3) == 0 || 
                        strncmp(ifa->ifa_name, "wlan", 4) == 0 ||
                        strncmp(ifa->ifa_name, "enp", 3) == 0) {
                        break;
                    }
                }
            }
        }
        freeifaddrs(ifaddrs_ptr);
    }
    
    printf("\n========================================\n");
    printf("Ready! Press Ctrl+C to stop\n");
    printf("========================================\n");
    printf("RTSP URL: rtsp://%s:%d%s\n", server_ip, RTSP_PORT, RTSP_PATH);
    printf("Resolution: %dx%d\n", DVS_IMG_WIDTH, DVS_IMG_HEIGHT);
    printf("Bitrate: %d Mbps\n", VENC_BITRATE / 1000000);
    printf("FPS: %d\n", VENC_FPS);
    printf("========================================\n\n");
    
    // 7. RTSP事件循环
    while (g_running) {
        rtsp_do_event(g_rtspDemo);
        usleep(10000);  // 10ms
    }
    
    // 8. 清理
    printf("\n[Main] Cleaning up...\n");
    
    g_running = RK_FALSE;
    pthread_join(venc_thread, NULL);
    pthread_join(rtsp_thread, NULL);
    
    // 停止VENC
    RK_MPI_VENC_StopRecvFrame(VENC_CHN_ID);
    destroy_venc(&g_vencCfg);
    
    // 销毁MB Pool
    RK_MPI_MB_DestroyPool(g_mbPool);
    free(g_yuv420_buffer);
    
    // 关闭RTSP
    rtsp_del_session(g_rtspSession);
    rtsp_del_demo(g_rtspDemo);
    
    // 关闭V4L2
    cleanup_v4l2();
    
    // 清理MPI
    RK_MPI_SYS_Exit();
    
    // 输出统计
    printf("\n========================================\n");
    printf("Final Statistics:\n");
    printf("========================================\n");
    printf("Total Frames:     %lu\n", (unsigned long)g_stats.total_frames);
    printf("Encoded Frames:   %lu\n", (unsigned long)g_stats.encoded_frames);
    printf("RTSP Sent Frames: %lu\n", (unsigned long)g_stats.rtsp_sent_frames);
    printf("Total Bytes:      %.2f MB\n", g_stats.total_bytes / (1024.0 * 1024.0));
    printf("Error Count:      %lu\n", (unsigned long)g_stats.error_count);
    printf("========================================\n");
    
    printf("\nGoodbye!\n");
    return 0;
}


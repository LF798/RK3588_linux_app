/*
 * EVS RTSP Server V2 - Shared Memory Based Architecture
 * 
 * 功能：从共享内存读取 EVS VPSS 数据，编码为 H264，通过 RTSP 服务传输
 * 架构：apx003_mpi_sample (VI→VPSS→SharedMem) + evs_rtsp_server_v2 (SharedMem→VENC→RTSP)
 * 
 * 设计理念：
 * - 完全复用 aps_rtsp_server_v2.c 的成熟架构
 * - 从 EVS 共享内存读取数据
 * - 使用独立的 VENC 通道（CHN=1，避免与 APS 冲突）
 * - 使用独立的 RTSP 端口（8555，避免与 APS 冲突）
 */

 #include <stdio.h>
 #include <stdlib.h>
 #include <string.h>
 #include <unistd.h>
 #include <pthread.h>
 #include <signal.h>
 #include <errno.h>
 #include <sys/mman.h>
 #include <fcntl.h>
 #include <semaphore.h>
 #include <sys/time.h>
 
 #include "rk_defines.h"
 #include "rk_debug.h"
 #include "rk_mpi_mb.h"
 #include "rk_mpi_sys.h"
 #include "rk_mpi_venc.h"
 #include "rk_mpi_cal.h"
 #include "rk_common.h"
 #include "rk_comm_venc.h"
 #include "test_common.h"
 #include "test_comm_utils.h"
 
 #include "rtsp_demo_2.h"
 
 // ==================== 配置参数 ====================
 
 // EVS YUV 数据规格（与 apx003_mpi_sample 的 EVS VPSS SHOW 输出一致）
 #define EVS_YUV_WIDTH               (960)   // EVS 显示宽度
 #define EVS_YUV_HEIGHT              (760)   // EVS 显示高度

// ✅ 帧元数据结构（与 apxGetData.c 保持一致）
typedef struct {
    RK_U64 u64PTS;          // 时间戳（微秒）
    RK_U32 u32FrameSeq;     // 帧序号
    RK_U32 u32Width;        // 宽度
    RK_U32 u32Height;       // 高度
    RK_U32 u32Reserved[4];  // 预留
} FRAME_METADATA_S;

// ✅ 共享内存数据长度：元数据 + YUV数据
#define EVS_YUV_DATA_LEN            (sizeof(FRAME_METADATA_S) + EVS_YUV_WIDTH * EVS_YUV_HEIGHT * 3 / 2)
#define EVS_YUV_ONLY_LEN            (EVS_YUV_WIDTH * EVS_YUV_HEIGHT * 3 / 2)
 
 // 共享内存配置（与 apx003_mpi_sample 的 EVS 配置一致）
 #define SHM_NAME                    "/dvsdatashm"
 #define SEM_WAIT_NAME               "/wait_dvs_sem"
 #define SEM_DONE_NAME               "/send_donedvs_sem"
 
 // VENC 配置（使用独立通道，避免与 APS 冲突）
 #define VENC_CHN_ID                 (1)           // 通道1（APS 使用通道0）
 #define VENC_BITRATE                (8000000)     // 8Mbps（EVS 细节更丰富）
 #define VENC_FPS                    (30)
 #define VENC_GOP                    (5)           // GOP=5，快速响应
 #define VENC_STREAM_BUFCNT          (10)          // 流缓冲数量
 
 // RTSP 配置（独立端口）
 #define RTSP_PORT                   (8555)        // 端口8555（APS 使用8554）
 #define RTSP_PATH                   "/evs_live"
 
 // MB Pool 配置
 #define MB_POOL_CNT                 (4)
 
 // ==================== 数据结构 ====================
 
 // 共享内存上下文
 typedef struct {
     int shm_fd;
     uint8_t *pYuvData;
     size_t data_len;
     sem_t *wait_sem;
     sem_t *done_sem;
 } SHM_CTX_S;
 
 // VENC 配置
 typedef struct {
     RK_S32 s32ChnId;
     VENC_CHN_ATTR_S stChnAttr;
 } VENC_CFG_S;
 
// RTSP 统计信息
typedef struct {
    RK_U64 u64FrameCount;
    RK_U64 u64ByteCount;
    RK_U64 u64ErrorCount;
    RK_U64 u64LastReportTime;
    RK_U64 u64StartTime;
} RTSP_STATS_S;

// ==================== 全局变量 ====================

// ✅ 全局时间戳跟踪（用于在 yuv_feed_thread 和 rtsp_send_thread 间传递时间戳）
static RK_U64 g_lastMetadataPTS = 0;        // 最新的硬件时间戳（微秒）
static RK_U32 g_lastMetadataSeq = 0;        // 最新的帧序号
static pthread_mutex_t g_ptsMutex = PTHREAD_MUTEX_INITIALIZER;
 
 static RK_BOOL bquit = RK_FALSE;
 static pthread_mutex_t g_rtspLock = PTHREAD_MUTEX_INITIALIZER;
 
 static SHM_CTX_S g_shmCtx = {0};
 static VENC_CFG_S g_vencCfg = {0};
 static MB_POOL g_mbPool = MB_INVALID_POOLID;
 static rtsp_demo_handle g_rtspDemo = NULL;
 static rtsp_session_handle g_rtspSession = NULL;
 static RTSP_STATS_S g_rtspStats = {0};
 
 // 运行配置
 static struct {
     int bitrate_override;
     int venc_stream_bufcnt;
     int shm_timeout_sec;
 } g_runCfg = {
     .bitrate_override = 0,
     .venc_stream_bufcnt = VENC_STREAM_BUFCNT,
     .shm_timeout_sec = 2,
 };
 
 // ==================== 信号处理 ====================
 
 static void sigterm_handler(int sig) {
     RK_LOGI("Received signal %d, exiting...", sig);
     bquit = RK_TRUE;
 }
 
 // ==================== 参数解析 ====================
 
 static void parse_args(int argc, char **argv) {
     for (int i = 1; i < argc; ++i) {
         if (!strncmp(argv[i], "--bitrate=", 10)) {
             g_runCfg.bitrate_override = atoi(argv[i] + 10);
         } else if (!strncmp(argv[i], "--venc-buf=", 11)) {
             g_runCfg.venc_stream_bufcnt = atoi(argv[i] + 11);
         } else if (!strncmp(argv[i], "--timeout=", 10)) {
             g_runCfg.shm_timeout_sec = atoi(argv[i] + 10);
         } else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
             printf("EVS RTSP Server V2 - Shared Memory Based\n");
             printf("Usage: %s [options]\n", argv[0]);
             printf("Options:\n");
             printf("  --bitrate=N     Set VENC bitrate (default: %d)\n", VENC_BITRATE);
             printf("  --venc-buf=N    Set VENC stream buffer count (default: %d)\n", VENC_STREAM_BUFCNT);
             printf("  --timeout=N     Set shared memory wait timeout in seconds (default: 2)\n");
             printf("  --help, -h      Show this help\n");
             printf("\n");
             printf("Note: apx003_mpi_sample must be running first to provide EVS data\n");
             exit(0);
         }
     }
 }
 
 // ==================== 共享内存管理 ====================
 
 static RK_S32 init_shared_memory(SHM_CTX_S *pCtx) {
     RK_LOGI("Initializing EVS shared memory...");
     
     // 1. 打开共享内存（只读模式）
     pCtx->shm_fd = shm_open(SHM_NAME, O_RDONLY, 0777);
     if (pCtx->shm_fd < 0) {
         RK_LOGE("shm_open(%s) failed: %s", SHM_NAME, strerror(errno));
         RK_LOGE("Make sure apx003_mpi_sample is running!");
         return RK_FAILURE;
     }
     
     pCtx->data_len = EVS_YUV_DATA_LEN;
     
     // 2. 映射共享内存
     pCtx->pYuvData = (uint8_t *)mmap(NULL, pCtx->data_len, PROT_READ, MAP_SHARED, pCtx->shm_fd, 0);
     if (pCtx->pYuvData == MAP_FAILED) {
         RK_LOGE("mmap failed: %s", strerror(errno));
         close(pCtx->shm_fd);
         return RK_FAILURE;
     }
     
     // 3. 打开信号量
     pCtx->wait_sem = sem_open(SEM_WAIT_NAME, 0);
     if (pCtx->wait_sem == SEM_FAILED) {
         RK_LOGE("sem_open(%s) failed: %s", SEM_WAIT_NAME, strerror(errno));
         munmap(pCtx->pYuvData, pCtx->data_len);
         close(pCtx->shm_fd);
         return RK_FAILURE;
     }
     
     pCtx->done_sem = sem_open(SEM_DONE_NAME, 0);
     if (pCtx->done_sem == SEM_FAILED) {
         RK_LOGE("sem_open(%s) failed: %s", SEM_DONE_NAME, strerror(errno));
         sem_close(pCtx->wait_sem);
         munmap(pCtx->pYuvData, pCtx->data_len);
         close(pCtx->shm_fd);
         return RK_FAILURE;
     }
     
     RK_LOGI("EVS shared memory initialized:");
     RK_LOGI("  - SHM: %s", SHM_NAME);
     RK_LOGI("  - Size: %zu bytes (%dx%d YUV420SP)", 
             pCtx->data_len, EVS_YUV_WIDTH, EVS_YUV_HEIGHT);
     
     return RK_SUCCESS;
 }
 
 static void deinit_shared_memory(SHM_CTX_S *pCtx) {
     if (pCtx->done_sem != SEM_FAILED && pCtx->done_sem != NULL) {
         sem_close(pCtx->done_sem);
         pCtx->done_sem = SEM_FAILED;
     }
     
     if (pCtx->wait_sem != SEM_FAILED && pCtx->wait_sem != NULL) {
         sem_close(pCtx->wait_sem);
         pCtx->wait_sem = SEM_FAILED;
     }
     
     if (pCtx->pYuvData != MAP_FAILED && pCtx->pYuvData != NULL) {
         munmap(pCtx->pYuvData, pCtx->data_len);
         pCtx->pYuvData = NULL;
     }
     
     if (pCtx->shm_fd >= 0) {
         close(pCtx->shm_fd);
         pCtx->shm_fd = -1;
     }
     
     RK_LOGI("EVS shared memory deinitialized");
 }
 
 // ==================== MB Pool ====================
 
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
 
 // ==================== VENC 管理 ====================
 
 static RK_S32 create_venc(VENC_CFG_S *pCfg) {
     RK_S32 s32Ret;
     
     memset(&pCfg->stChnAttr, 0, sizeof(VENC_CHN_ATTR_S));
     
     // 编码器属性
     pCfg->stChnAttr.stVencAttr.enType = RK_VIDEO_ID_AVC;
     pCfg->stChnAttr.stVencAttr.enPixelFormat = RK_FMT_YUV420SP;
     pCfg->stChnAttr.stVencAttr.u32PicWidth = EVS_YUV_WIDTH;
     pCfg->stChnAttr.stVencAttr.u32PicHeight = EVS_YUV_HEIGHT;
     pCfg->stChnAttr.stVencAttr.u32VirWidth = EVS_YUV_WIDTH;
     pCfg->stChnAttr.stVencAttr.u32VirHeight = EVS_YUV_HEIGHT;
     pCfg->stChnAttr.stVencAttr.u32StreamBufCnt = g_runCfg.venc_stream_bufcnt;
     pCfg->stChnAttr.stVencAttr.u32BufSize = EVS_YUV_WIDTH * EVS_YUV_HEIGHT;
     pCfg->stChnAttr.stVencAttr.u32Profile = H264E_PROFILE_MAIN;
     
     // 码率控制
     int bitrate = (g_runCfg.bitrate_override > 0) ? g_runCfg.bitrate_override : VENC_BITRATE;
     pCfg->stChnAttr.stRcAttr.enRcMode = VENC_RC_MODE_H264CBR;
     pCfg->stChnAttr.stRcAttr.stH264Cbr.u32Gop = VENC_GOP;
     pCfg->stChnAttr.stRcAttr.stH264Cbr.u32BitRate = bitrate;
     pCfg->stChnAttr.stRcAttr.stH264Cbr.fr32DstFrameRateDen = 1;
     pCfg->stChnAttr.stRcAttr.stH264Cbr.fr32DstFrameRateNum = VENC_FPS;
     
     // 创建VENC通道
     s32Ret = RK_MPI_VENC_CreateChn(pCfg->s32ChnId, &pCfg->stChnAttr);
     if (s32Ret != RK_SUCCESS) {
         RK_LOGE("RK_MPI_VENC_CreateChn failed: 0x%x", s32Ret);
         return s32Ret;
     }
     
     RK_LOGI("VENC created: Chn=%d, %dx%d, BitRate=%d, FPS=%d, BufCnt=%d",
             pCfg->s32ChnId, EVS_YUV_WIDTH, EVS_YUV_HEIGHT, bitrate, VENC_FPS,
             g_runCfg.venc_stream_bufcnt);
     
     return RK_SUCCESS;
 }
 
 static RK_S32 start_venc_recv(VENC_CFG_S *pCfg) {
     VENC_RECV_PIC_PARAM_S stRecvParam;
     memset(&stRecvParam, 0, sizeof(stRecvParam));
     stRecvParam.s32RecvPicNum = -1;
     
     RK_S32 s32Ret = RK_MPI_VENC_StartRecvFrame(pCfg->s32ChnId, &stRecvParam);
     if (s32Ret != RK_SUCCESS) {
         RK_LOGE("RK_MPI_VENC_StartRecvFrame failed: 0x%x", s32Ret);
         return s32Ret;
     }
     
     RK_LOGI("VENC started receiving frames");
     
     s32Ret = RK_MPI_VENC_RequestIDR(pCfg->s32ChnId, RK_TRUE);
     if (s32Ret != RK_SUCCESS) {
         RK_LOGW("RK_MPI_VENC_RequestIDR failed: 0x%x", s32Ret);
     } else {
         RK_LOGI("✓ Requested IDR frame");
     }
     
     return RK_SUCCESS;
 }
 
 static void destroy_venc(VENC_CFG_S *pCfg) {
     RK_MPI_VENC_StopRecvFrame(pCfg->s32ChnId);
     RK_MPI_VENC_DestroyChn(pCfg->s32ChnId);
     RK_LOGI("VENC destroyed");
 }
 
 // ==================== RTSP 管理 ====================
 
 static RK_S32 init_rtsp_server(void) {
     g_rtspDemo = rtsp_new_demo(RTSP_PORT);
     if (g_rtspDemo == NULL) {
         RK_LOGE("rtsp_new_demo failed");
         return RK_FAILURE;
     }
     
     g_rtspSession = rtsp_new_session(g_rtspDemo, RTSP_PATH);
     if (g_rtspSession == NULL) {
         RK_LOGE("rtsp_new_session failed");
         rtsp_del_demo(g_rtspDemo);
         g_rtspDemo = NULL;
         return RK_FAILURE;
     }
     
     RK_LOGI("RTSP server started:");
     RK_LOGI("  - Port: %d", RTSP_PORT);
     RK_LOGI("  - Path: %s", RTSP_PATH);
     RK_LOGI("  - URL: rtsp://<ip>:%d%s", RTSP_PORT, RTSP_PATH);
     
     return RK_SUCCESS;
 }
 
 static void deinit_rtsp_server(void) {
     if (g_rtspSession) {
         rtsp_del_session(g_rtspSession);
         g_rtspSession = NULL;
     }
     if (g_rtspDemo) {
         rtsp_del_demo(g_rtspDemo);
         g_rtspDemo = NULL;
     }
     RK_LOGI("RTSP server stopped");
 }
 
 // ==================== YUV 送帧线程 ====================
 
 void *yuv_feed_thread(void *arg) {
     RK_S32 s32Ret;
     VIDEO_FRAME_INFO_S stFrame;
     MB_BLK mbBlk;
     RK_U64 frameSeq = 0;
     struct timespec timeout;
     int consecutive_timeouts = 0;
     
     RK_LOGI("EVS YUV feed thread started");
     RK_LOGI("Timeout: %d seconds", g_runCfg.shm_timeout_sec);
     
     while (!bquit) {
         // 1. 等待数据 ready
         clock_gettime(CLOCK_REALTIME, &timeout);
         timeout.tv_sec += g_runCfg.shm_timeout_sec;
         
         s32Ret = sem_timedwait(g_shmCtx.wait_sem, &timeout);
         if (s32Ret < 0) {
             if (errno == ETIMEDOUT) {
                 consecutive_timeouts++;
                 if (consecutive_timeouts <= 3 || consecutive_timeouts % 30 == 0) {
                     RK_LOGW("Timeout waiting for EVS data (count=%d)", consecutive_timeouts);
                 }
                 // 超时时重用旧数据（与 usb_app 一致）
             } else {
                 RK_LOGE("sem_timedwait failed: %s", strerror(errno));
                 break;
             }
         } else {
             consecutive_timeouts = 0;
         }
         
        // ✅ 2. 读取元数据（包含时间戳）
        FRAME_METADATA_S metadata;
        memcpy(&metadata, g_shmCtx.pYuvData, sizeof(FRAME_METADATA_S));
        
        // 3. 分配 MB
        mbBlk = RK_MPI_MB_GetMB(g_mbPool, EVS_YUV_ONLY_LEN, RK_TRUE);
         if (mbBlk == NULL) {
             RK_LOGE("RK_MPI_MB_GetMB failed");
             sem_post(g_shmCtx.done_sem);
             usleep(10000);
             continue;
         }
         
        // 4. 复制YUV数据到 MB（跳过元数据）
         uint8_t *pMbVirAddr = RK_MPI_MB_Handle2VirAddr(mbBlk);
         if (pMbVirAddr == NULL) {
             RK_LOGE("RK_MPI_MB_Handle2VirAddr failed");
             RK_MPI_MB_ReleaseMB(mbBlk);
             sem_post(g_shmCtx.done_sem);
             continue;
         }
         
        // 调试：打印时间戳（前10帧）
        if (frameSeq < 10) {
            RK_LOGI("EVS Metadata - PTS=%llu us (%.3f sec), Seq=%u, Size=%ux%u",
                    metadata.u64PTS, metadata.u64PTS / 1000000.0, 
                    metadata.u32FrameSeq, metadata.u32Width, metadata.u32Height);
        }
        
        // ✅ 从共享内存偏移位置复制YUV数据（跳过元数据）
        memcpy(pMbVirAddr, g_shmCtx.pYuvData + sizeof(FRAME_METADATA_S), EVS_YUV_ONLY_LEN);
         RK_MPI_SYS_MmzFlushCache(mbBlk, RK_FALSE);
         
        // 5. 通知生产者已完成
         sem_post(g_shmCtx.done_sem);
         
        // 6. 构造帧信息
         memset(&stFrame, 0, sizeof(stFrame));
         stFrame.stVFrame.pMbBlk = mbBlk;
         stFrame.stVFrame.u32Width = EVS_YUV_WIDTH;
         stFrame.stVFrame.u32Height = EVS_YUV_HEIGHT;
         stFrame.stVFrame.u32VirWidth = EVS_YUV_WIDTH;
         stFrame.stVFrame.u32VirHeight = EVS_YUV_HEIGHT;
         stFrame.stVFrame.enPixelFormat = RK_FMT_YUV420SP;
         stFrame.stVFrame.enCompressMode = COMPRESS_MODE_NONE;
        
        // ✅ 使用从共享内存读取的真实硬件时间戳
        stFrame.stVFrame.u64PTS = metadata.u64PTS;
        stFrame.stVFrame.u64PrivateData = metadata.u32FrameSeq;
        
        // ✅ 保存时间戳到全局变量，供 rtsp_send_thread 使用
        pthread_mutex_lock(&g_ptsMutex);
        g_lastMetadataPTS = metadata.u64PTS;
        g_lastMetadataSeq = metadata.u32FrameSeq;
        pthread_mutex_unlock(&g_ptsMutex);
         
         // 6. 送入 VENC
         s32Ret = RK_MPI_VENC_SendFrame(VENC_CHN_ID, &stFrame, 1000);
         if (s32Ret != RK_SUCCESS) {
             if (frameSeq < 10 || frameSeq % 100 == 0) {
                 RK_LOGE("RK_MPI_VENC_SendFrame failed: 0x%x, frame=%llu", s32Ret, frameSeq);
             }
         }
         
         // 7. 释放 MB
         RK_MPI_MB_ReleaseMB(mbBlk);
         
         frameSeq++;
         
        // ✅ 定期打印时间戳信息
         if (frameSeq % 100 == 0) {
            RK_LOGI("EVS Frame %llu: PTS=%llu us (%.3f sec)", 
                    frameSeq, metadata.u64PTS, metadata.u64PTS / 1000000.0);
         }
     }
     
     RK_LOGI("EVS YUV feed thread stopped");
     return NULL;
 }
 
 // ==================== RTSP 发送线程 ====================
 
 void *rtsp_send_thread(void *arg) {
     RK_S32 s32Ret;
     VENC_STREAM_S stStream;
     VENC_PACK_S stPack;
     uint8_t sps_pps_buf[512];
     int sps_pps_len = 0;
     RK_BOOL got_sps_pps = RK_FALSE;
     
     RK_LOGI("RTSP send thread started");
     
     memset(&stStream, 0, sizeof(stStream));
     stStream.pstPack = &stPack;
     
     g_rtspStats.u64StartTime = TEST_COMM_GetNowUs();
     g_rtspStats.u64LastReportTime = g_rtspStats.u64StartTime;
     
     while (!bquit) {
         s32Ret = RK_MPI_VENC_GetStream(VENC_CHN_ID, &stStream, 200);
         
         if (s32Ret != RK_SUCCESS) {
             if (s32Ret != RK_ERR_VENC_BUF_EMPTY && (RK_U32)s32Ret != 0xA0048006) {
                 RK_LOGE("RK_MPI_VENC_GetStream failed: 0x%x", s32Ret);
             }
             usleep(10000);
             continue;
         }
         
         if (stStream.u32PackCount == 0 || stStream.pstPack == NULL) {
             RK_MPI_VENC_ReleaseStream(VENC_CHN_ID, &stStream);
             continue;
         }
         
         for (RK_U32 i = 0; i < stStream.u32PackCount; i++) {
             VENC_PACK_S *pPack = &stStream.pstPack[i];
             RK_U8 *pData = (RK_U8 *)RK_MPI_MB_Handle2VirAddr(pPack->pMbBlk);
             
             if (pData == NULL) {
                 continue;
             }
             
             // 提取 SPS/PPS
             if (!got_sps_pps && pPack->DataType.enH264EType == H264E_NALU_IDRSLICE) {
                 // 从 IDR 帧中扫描 SPS/PPS
                 RK_U8 *pScan = pData + pPack->u32Offset;
                 RK_U32 scanLen = pPack->u32Len;
                 int sps_len = 0, pps_len = 0;
                 
                 for (RK_U32 pos = 0; pos < scanLen - 4; pos++) {
                     if (pScan[pos] == 0 && pScan[pos+1] == 0 && pScan[pos+2] == 0 && pScan[pos+3] == 1) {
                         RK_U32 naluStart = pos + 4;
                         if (naluStart >= scanLen) continue;
                         
                         RK_U8 naluType = pScan[naluStart] & 0x1F;
                         
                         // 查找 NALU 结束位置
                         RK_U32 naluEnd = scanLen;
                         for (RK_U32 np = naluStart + 1; np < scanLen - 3; np++) {
                             if (pScan[np] == 0 && pScan[np+1] == 0 && 
                                 (pScan[np+2] == 1 || (pScan[np+2] == 0 && pScan[np+3] == 1))) {
                                 naluEnd = np;
                                 break;
                             }
                         }
                         
                         RK_U32 totalLen = naluEnd - pos;
                         
                         if (naluType == 7 && sps_len == 0 && totalLen < 256) {  // SPS
                             memcpy(sps_pps_buf, &pScan[pos], totalLen);
                             sps_len = totalLen;
                             RK_LOGI("Found SPS, len=%d", sps_len);
                         } else if (naluType == 8 && pps_len == 0 && totalLen < 256) {  // PPS
                             memcpy(sps_pps_buf + sps_len, &pScan[pos], totalLen);
                             pps_len = totalLen;
                             RK_LOGI("Found PPS, len=%d", pps_len);
                         }
                         
                         pos = naluEnd - 1;
                     }
                 }
                 
                 if (sps_len > 0 && pps_len > 0) {
                     sps_pps_len = sps_len + pps_len;
                     pthread_mutex_lock(&g_rtspLock);
                     s32Ret = rtsp_set_video(g_rtspSession, RTSP_CODEC_ID_VIDEO_H264,
                                           sps_pps_buf, sps_pps_len);
                     pthread_mutex_unlock(&g_rtspLock);
                     
                     if (s32Ret == 0) {
                         got_sps_pps = RK_TRUE;
                         RK_LOGI("✓ RTSP video codec set (SPS+PPS=%d bytes)", sps_pps_len);
                     }
                 }
             }
             
            // 发送到 RTSP
            if (got_sps_pps) {
                // ✅ 使用硬件时间戳而非软件时间戳
                RK_U64 pts;
                pthread_mutex_lock(&g_ptsMutex);
                pts = g_lastMetadataPTS;  // 使用 VI 层的硬件时间戳
                RK_U32 frameSeq = g_lastMetadataSeq;
                pthread_mutex_unlock(&g_ptsMutex);
                
                // ⚠️ 验证：VENC 输出流是否包含 PTS
                if (stStream.pstPack[0].u64PTS != 0) {
                    pts = stStream.pstPack[0].u64PTS;
                    if (g_rtspStats.u64FrameCount < 10) {
                        RK_LOGI("✓ Using VENC output PTS: %llu us (%.3f sec)", 
                                pts, pts / 1000000.0);
                    }
                } else {
                    if (g_rtspStats.u64FrameCount < 10) {
                        RK_LOGI("⚠️ VENC PTS=0, using global metadata PTS: %llu us (%.3f sec)", 
                                pts, pts / 1000000.0);
                    }
                }
                
                pthread_mutex_lock(&g_rtspLock);
                s32Ret = rtsp_tx_video(g_rtspSession, pData + pPack->u32Offset,
                                      pPack->u32Len, pts);
                pthread_mutex_unlock(&g_rtspLock);
                 
                 if (s32Ret > 0) {
                     g_rtspStats.u64FrameCount++;
                     g_rtspStats.u64ByteCount += s32Ret;
                 } else {
                     g_rtspStats.u64ErrorCount++;
                 }
             }
         }
         
         RK_MPI_VENC_ReleaseStream(VENC_CHN_ID, &stStream);
         
         // 定期统计
         RK_U64 now = TEST_COMM_GetNowUs();
         if (now - g_rtspStats.u64LastReportTime > 5000000) {
             double fps = g_rtspStats.u64FrameCount * 1000000.0 / (now - g_rtspStats.u64StartTime + 1);
             double bitrate = g_rtspStats.u64ByteCount * 8.0 / 1000000.0 / 
                            ((now - g_rtspStats.u64StartTime) / 1000000.0 + 0.001);
             
            // ✅ 添加时间戳信息到统计报告
            pthread_mutex_lock(&g_ptsMutex);
            RK_U64 currentPTS = g_lastMetadataPTS;
            RK_U32 currentSeq = g_lastMetadataSeq;
            pthread_mutex_unlock(&g_ptsMutex);
            
            RK_LOGI("EVS RTSP: Frames=%llu, Errors=%llu, FPS=%.1f, Bitrate=%.1f Mbps",
                    g_rtspStats.u64FrameCount, g_rtspStats.u64ErrorCount, fps, bitrate);
            RK_LOGI("  Timestamp: PTS=%llu us (%.3f sec), FrameSeq=%u",
                    currentPTS, currentPTS / 1000000.0, currentSeq);
            
            g_rtspStats.u64LastReportTime = now;
         }
     }
     
     RK_LOGI("RTSP send thread stopped");
     return NULL;
 }
 
 // ==================== 主函数 ====================
 
 int main(int argc, char *argv[]) {
     RK_S32 s32Ret;
     pthread_t feed_tid, rtsp_tid;
     
     printf("========================================\n");
     printf("EVS RTSP Server V2\n");
     printf("========================================\n");
     printf("Architecture: SharedMemory → VENC → RTSP\n");
     printf("========================================\n");
     
     // 解析参数
     parse_args(argc, argv);
     
     // 注册信号
     signal(SIGINT, sigterm_handler);
     signal(SIGTERM, sigterm_handler);
     
     // 1. 初始化 MPI
     RK_LOGI("[1/6] Initializing MPI system...");
     s32Ret = RK_MPI_SYS_Init();
     if (s32Ret != RK_SUCCESS) {
         RK_LOGE("RK_MPI_SYS_Init failed: 0x%x", s32Ret);
         return -1;
     }
     
     // 2. 初始化共享内存
     RK_LOGI("[2/6] Initializing shared memory...");
     s32Ret = init_shared_memory(&g_shmCtx);
     if (s32Ret != RK_SUCCESS) {
         RK_LOGE("init_shared_memory failed");
         goto cleanup;
     }
     
     // 3. 创建 MB Pool
     RK_LOGI("[3/6] Creating MB pool...");
     g_mbPool = create_yuv_mb_pool(EVS_YUV_WIDTH, EVS_YUV_HEIGHT, MB_POOL_CNT);
     if (g_mbPool == MB_INVALID_POOLID) {
         RK_LOGE("create_yuv_mb_pool failed");
         goto cleanup;
     }
     
     // 4. 创建 VENC
     RK_LOGI("[4/6] Creating VENC channel...");
     g_vencCfg.s32ChnId = VENC_CHN_ID;
     s32Ret = create_venc(&g_vencCfg);
     if (s32Ret != RK_SUCCESS) {
         RK_LOGE("create_venc failed");
         goto cleanup;
     }
     
     s32Ret = start_venc_recv(&g_vencCfg);
     if (s32Ret != RK_SUCCESS) {
         RK_LOGE("start_venc_recv failed");
         goto cleanup;
     }
     
     // 5. 初始化 RTSP
     RK_LOGI("[5/6] Initializing RTSP server...");
     s32Ret = init_rtsp_server();
     if (s32Ret != RK_SUCCESS) {
         RK_LOGE("init_rtsp_server failed");
         goto cleanup;
     }
     
     // 6. 启动线程
     RK_LOGI("[6/6] Starting threads...");
     pthread_create(&feed_tid, NULL, yuv_feed_thread, NULL);
     pthread_create(&rtsp_tid, NULL, rtsp_send_thread, NULL);
     
     printf("\n========================================\n");
     printf("EVS RTSP Server V2 is running!\n");
     printf("========================================\n");
     printf("RTSP URL: rtsp://<ip>:%d%s\n", RTSP_PORT, RTSP_PATH);
     printf("Resolution: %dx%d\n", EVS_YUV_WIDTH, EVS_YUV_HEIGHT);
     printf("Bitrate: %.1f Mbps\n", VENC_BITRATE / 1000000.0);
     printf("Press Ctrl+C to stop\n");
     printf("========================================\n\n");
     
     // 7. RTSP 事件循环
     while (!bquit) {
         rtsp_do_event(g_rtspDemo);
         usleep(10000);
     }
     
     // 8. 清理
     RK_LOGI("Cleaning up...");
     bquit = RK_TRUE;
     
     pthread_join(feed_tid, NULL);
     pthread_join(rtsp_tid, NULL);
     
 cleanup:
     deinit_rtsp_server();
     destroy_venc(&g_vencCfg);
     
     if (g_mbPool != MB_INVALID_POOLID) {
         RK_MPI_MB_DestroyPool(g_mbPool);
     }
     
     deinit_shared_memory(&g_shmCtx);
     RK_MPI_SYS_Exit();
     
     printf("\nEVS RTSP Server V2 stopped\n");
     return 0;
 }
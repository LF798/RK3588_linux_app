/*
 * VENC SendFrame 测试工具
 * 用于诊断 VENC SendFrame 是否正常工作
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>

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

#define YUV_WIDTH   768
#define YUV_HEIGHT  608
#define YUV_SIZE    (YUV_WIDTH * YUV_HEIGHT * 3 / 2)
#define VENC_CHN    0

static RK_BOOL bquit = RK_FALSE;

static void sigterm_handler(int sig) {
    bquit = RK_TRUE;
}

// 创建测试用的YUV数据（灰色渐变）
static void fill_test_yuv(uint8_t *pData, int frame) {
    int ySize = YUV_WIDTH * YUV_HEIGHT;
    int uvSize = ySize / 2;
    
    // Y通道：灰度值随帧数变化
    uint8_t gray = (frame % 256);
    memset(pData, gray, ySize);
    
    // UV通道：固定为128（灰色）
    memset(pData + ySize, 128, uvSize);
}

int main(int argc, char **argv) {
    RK_S32 s32Ret;
    MB_POOL mbPool;
    VENC_CHN_ATTR_S stVencAttr;
    
    printf("=== VENC SendFrame Test ===\n");
    
    signal(SIGINT, sigterm_handler);
    
    // 1. 初始化MPP
    s32Ret = RK_MPI_SYS_Init();
    if (s32Ret != RK_SUCCESS) {
        printf("ERROR: RK_MPI_SYS_Init failed: 0x%x\n", s32Ret);
        return -1;
    }
    printf("[OK] MPP initialized\n");
    
    // 2. 创建MB Pool
    PIC_BUF_ATTR_S stPicBuf;
    MB_PIC_CAL_S stMbPicCal;
    MB_POOL_CONFIG_S stMbPoolCfg;
    
    stPicBuf.u32Width = YUV_WIDTH;
    stPicBuf.u32Height = YUV_HEIGHT;
    stPicBuf.enPixelFormat = RK_FMT_YUV420SP;
    stPicBuf.enCompMode = COMPRESS_MODE_NONE;
    
    s32Ret = RK_MPI_CAL_COMM_GetPicBufferSize(&stPicBuf, &stMbPicCal);
    if (s32Ret != RK_SUCCESS) {
        printf("ERROR: GetPicBufferSize failed: 0x%x\n", s32Ret);
        goto EXIT;
    }
    
    memset(&stMbPoolCfg, 0, sizeof(stMbPoolCfg));
    stMbPoolCfg.u64MBSize = stMbPicCal.u32MBSize;
    stMbPoolCfg.u32MBCnt = 4;
    stMbPoolCfg.enAllocType = MB_ALLOC_TYPE_DMA;
    stMbPoolCfg.bPreAlloc = RK_TRUE;
    
    mbPool = RK_MPI_MB_CreatePool(&stMbPoolCfg);
    if (mbPool == MB_INVALID_POOLID) {
        printf("ERROR: CreatePool failed\n");
        goto EXIT;
    }
    printf("[OK] MB Pool created: %u buffers\n", stMbPoolCfg.u32MBCnt);
    
    // 3. 创建VENC
    memset(&stVencAttr, 0, sizeof(stVencAttr));
    stVencAttr.stVencAttr.enType = RK_VIDEO_ID_AVC;
    stVencAttr.stVencAttr.enPixelFormat = RK_FMT_YUV420SP;
    stVencAttr.stVencAttr.u32PicWidth = YUV_WIDTH;
    stVencAttr.stVencAttr.u32PicHeight = YUV_HEIGHT;
    stVencAttr.stVencAttr.u32VirWidth = YUV_WIDTH;
    stVencAttr.stVencAttr.u32VirHeight = YUV_HEIGHT;
    stVencAttr.stVencAttr.u32StreamBufCnt = 6;
    stVencAttr.stVencAttr.u32Profile = H264E_PROFILE_MAIN;
    
    stVencAttr.stRcAttr.enRcMode = VENC_RC_MODE_H264CBR;
    stVencAttr.stRcAttr.stH264Cbr.u32Gop = 30;
    stVencAttr.stRcAttr.stH264Cbr.u32BitRate = 2000000;
    stVencAttr.stRcAttr.stH264Cbr.fr32DstFrameRateDen = 1;
    stVencAttr.stRcAttr.stH264Cbr.fr32DstFrameRateNum = 30;
    
    s32Ret = RK_MPI_VENC_CreateChn(VENC_CHN, &stVencAttr);
    if (s32Ret != RK_SUCCESS) {
        printf("ERROR: VENC_CreateChn failed: 0x%x\n", s32Ret);
        goto EXIT_POOL;
    }
    printf("[OK] VENC created\n");
    
    // 4. 启动VENC接收
    VENC_RECV_PIC_PARAM_S stRecvParam;
    memset(&stRecvParam, 0, sizeof(stRecvParam));
    stRecvParam.s32RecvPicNum = -1;
    
    s32Ret = RK_MPI_VENC_StartRecvFrame(VENC_CHN, &stRecvParam);
    if (s32Ret != RK_SUCCESS) {
        printf("ERROR: StartRecvFrame failed: 0x%x\n", s32Ret);
        goto EXIT_VENC;
    }
    printf("[OK] VENC started receiving\n");
    
    // 5. 发送测试帧
    printf("\n=== Sending test frames ===\n");
    
    for (int i = 0; i < 100 && !bquit; i++) {
        // 分配MB
        MB_BLK mbBlk = RK_MPI_MB_GetMB(mbPool, YUV_SIZE, RK_TRUE);
        if (mbBlk == RK_NULL) {
            printf("[%d] ERROR: GetMB failed\n", i);
            usleep(100000);
            continue;
        }
        
        // 填充测试数据
        uint8_t *pData = RK_MPI_MB_Handle2VirAddr(mbBlk);
        fill_test_yuv(pData, i);
        RK_MPI_SYS_MmzFlushCache(mbBlk, RK_FALSE);
        
        // 构造frame
        VIDEO_FRAME_INFO_S stFrame;
        memset(&stFrame, 0, sizeof(stFrame));
        stFrame.stVFrame.pMbBlk = mbBlk;
        stFrame.stVFrame.u32Width = YUV_WIDTH;
        stFrame.stVFrame.u32Height = YUV_HEIGHT;
        stFrame.stVFrame.u32VirWidth = YUV_WIDTH;
        stFrame.stVFrame.u32VirHeight = YUV_HEIGHT;
        stFrame.stVFrame.enPixelFormat = RK_FMT_YUV420SP;
        stFrame.stVFrame.enCompressMode = COMPRESS_MODE_NONE;
        stFrame.stVFrame.u64PTS = TEST_COMM_GetNowUs();
        stFrame.stVFrame.u64PrivateData = i;
        
        // 发送到VENC
        printf("[%d] Sending frame to VENC (gray=%d)...", i, i % 256);
        fflush(stdout);
        
        s32Ret = RK_MPI_VENC_SendFrame(VENC_CHN, &stFrame, 1000);
        if (s32Ret != RK_SUCCESS) {
            printf(" FAILED: 0x%x\n", s32Ret);
        } else {
            printf(" OK\n");
        }
        
        // 释放MB
        RK_MPI_MB_ReleaseMB(mbBlk);
        
        // 检查VENC状态
        if (i % 10 == 9) {
            VENC_CHN_STATUS_S stStat;
            memset(&stStat, 0, sizeof(stStat));
            RK_MPI_VENC_QueryStatus(VENC_CHN, &stStat);
            printf("  VENC Status: leftRecv=%u, leftEnc=%u, leftStream=%u\n",
                   stStat.u32LeftRecvPics, stStat.u32LeftEncPics, stStat.u32LeftStreamFrames);
        }
        
        usleep(33000);  // ~30fps
    }
    
    printf("\n=== Test completed ===\n");
    
    // 6. 获取并统计编码流
    printf("\n=== Reading encoded streams ===\n");
    int stream_count = 0;
    for (int i = 0; i < 50 && !bquit; i++) {
        VENC_STREAM_S stStream;
        memset(&stStream, 0, sizeof(stStream));
        
        s32Ret = RK_MPI_VENC_GetStream(VENC_CHN, &stStream, 100);
        if (s32Ret == RK_SUCCESS) {
            printf("[%d] Got stream: %u packs, total %u bytes\n",
                   stream_count, stStream.u32PackCount,
                   stStream.pstPack[0].u32Len);
            RK_MPI_VENC_ReleaseStream(VENC_CHN, &stStream);
            stream_count++;
        } else if (s32Ret == RK_ERR_VENC_BUF_EMPTY) {
            // 正常，继续等待
        } else {
            printf("[%d] GetStream failed: 0x%x\n", i, s32Ret);
        }
        usleep(10000);
    }
    
    printf("Total streams received: %d\n", stream_count);
    
    // 清理
    RK_MPI_VENC_StopRecvFrame(VENC_CHN);
EXIT_VENC:
    RK_MPI_VENC_DestroyChn(VENC_CHN);
EXIT_POOL:
    RK_MPI_MB_DestroyPool(mbPool);
EXIT:
    RK_MPI_SYS_Exit();
    
    printf("=== Test exited ===\n");
    return 0;
}


/**
 * @file evsGetdata_venc.h
 * @brief EVS V4L2数据采集接口 - 用于VENC压缩
 * @description 导出evsGetdata.c中的V4L2函数，供外部使用
 */

#ifndef EVSGETDATA_VENC_H
#define EVSGETDATA_VENC_H

#include "apsGetdata.h"  // 包含 struct buffer 定义

#ifdef __cplusplus
extern "C" {
#endif

// 设备初始化
extern int dvs_fd;
extern int dvsInit(void);
extern void dvsDeinit(void);

// 帧获取
extern int get_frame(int video_fd);

// 缓冲区访问
extern struct buffer *dvs_usr_buf;
extern unsigned int n_buffers;

// 设备配置（用于外部访问）
#define DVS_DEV_NAME "/dev/video1"
#define DVS_IMG_WIDTH 4096
#define DVS_IMG_HEIGHT 512
#define DVS_PIXEL_FMT 0x42475242  // V4L2_PIX_FMT_SBGGR8

#ifdef __cplusplus
}
#endif

#endif // EVSGETDATA_VENC_H


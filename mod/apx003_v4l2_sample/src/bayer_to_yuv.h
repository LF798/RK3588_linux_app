/**
 * @file bayer_to_yuv.h
 * @brief Bayer格式到YUV420转换函数
 * @description 将Bayer格式(SBGGR8)转换为YUV420SP (NV12)格式，用于VENC编码
 */

#ifndef BAYER_TO_YUV_H
#define BAYER_TO_YUV_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 将Bayer格式(SBGGR8)转换为YUV420SP (NV12)
 * @param bayer_data 输入的Bayer数据（SBGGR8格式，单字节/像素）
 * @param yuv420_data 输出的YUV420SP数据（NV12格式）
 * @param width 图像宽度（像素）
 * @param height 图像高度（像素）
 * @return 0成功，-1失败
 * 
 * @note YUV420SP (NV12)格式：
 *   - Y平面：width × height 字节（亮度）
 *   - UV平面：width × height / 2 字节（UV交错）
 *   - 总大小：width × height × 3 / 2 字节
 * 
 * @note 对于EVS单色相机：
 *   - Y平面：直接使用Bayer数据（或提取G通道）
 *   - U/V平面：设为中性值128（无色彩信息）
 */
int bayer_to_yuv420sp(const uint8_t *bayer_data,
                      uint8_t *yuv420_data,
                      uint32_t width,
                      uint32_t height);

/**
 * @brief 将Bayer格式转换为YUV420SP，提取G通道作为Y
 * @param bayer_data 输入的Bayer数据（SBGGR8格式）
 * @param yuv420_data 输出的YUV420SP数据
 * @param width 图像宽度
 * @param height 图像高度
 * @return 0成功，-1失败
 * 
 * @note SBGGR8格式布局：
 *   B G B G ...
 *   G R G R ...
 *   提取G通道更准确，但直接使用Bayer数据差异不大
 */
int bayer_to_yuv420sp_extract_g(const uint8_t *bayer_data,
                                 uint8_t *yuv420_data,
                                 uint32_t width,
                                 uint32_t height);

#ifdef __cplusplus
}
#endif

#endif // BAYER_TO_YUV_H


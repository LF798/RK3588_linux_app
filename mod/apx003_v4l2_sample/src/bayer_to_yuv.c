/**
 * @file bayer_to_yuv.c
 * @brief Bayer格式到YUV420转换实现
 */

#include "bayer_to_yuv.h"
#include <string.h>
#include <stdio.h>

/**
 * @brief 简单转换：直接使用Bayer数据作为Y平面
 */
int bayer_to_yuv420sp(const uint8_t *bayer_data,
                      uint8_t *yuv420_data,
                      uint32_t width,
                      uint32_t height)
{
    if (!bayer_data || !yuv420_data || width == 0 || height == 0) {
        return -1;
    }
    
    size_t y_size = width * height;
    size_t uv_size = y_size / 2;  // YUV420: U和V各为Y的1/4，交错存储
    
    // Y平面：直接使用Bayer数据
    // 注意：对于SBGGR8格式，直接使用可能不是最准确的，
    // 但对于EVS单色相机，差异可以忽略
    memcpy(yuv420_data, bayer_data, y_size);
    
    // UV平面：设为中性值128（单色图像，无色彩信息）
    // NV12格式：UV交错存储（U0, V0, U1, V1, ...）
    uint8_t *uv_plane = yuv420_data + y_size;
    memset(uv_plane, 128, uv_size);
    
    return 0;
}

/**
 * @brief 提取G通道作为Y平面（更准确的转换）
 * 
 * SBGGR8格式布局（2×2重复模式）：
 *   B G B G ...
 *   G R G R ...
 *   B G B G ...
 *   G R G R ...
 * 
 * 对于偶数行（y % 2 == 0）：
 *   - 偶数列（x % 2 == 0）：B
 *   - 奇数列（x % 2 == 1）：G
 * 
 * 对于奇数行（y % 2 == 1）：
 *   - 偶数列（x % 2 == 0）：G
 *   - 奇数列（x % 2 == 1）：R
 * 
 * 提取G通道的位置：
 *   - 偶数行奇数列：bayer[y*width + x]
 *   - 奇数行偶数列：bayer[y*width + x]
 */
int bayer_to_yuv420sp_extract_g(const uint8_t *bayer_data,
                                 uint8_t *yuv420_data,
                                 uint32_t width,
                                 uint32_t height)
{
    if (!bayer_data || !yuv420_data || width == 0 || height == 0) {
        return -1;
    }
    
    size_t y_size = width * height;
    size_t uv_size = y_size / 2;
    uint8_t *y_plane = yuv420_data;
    uint8_t *uv_plane = yuv420_data + y_size;
    
    // 提取G通道作为Y平面
    // 简化处理：对于G通道位置，直接使用；对于非G位置，使用相邻G的平均值
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t idx = y * width + x;
            uint8_t pixel;
            
            // 判断是否为G通道位置
            if ((y % 2 == 0 && x % 2 == 1) || (y % 2 == 1 && x % 2 == 0)) {
                // G通道位置：直接使用
                pixel = bayer_data[idx];
            } else {
                // 非G通道位置：使用相邻G的平均值（简化插值）
                uint32_t sum = 0;
                uint32_t count = 0;
                
                // 检查上方的G
                if (y > 0) {
                    if (x % 2 == 1) {
                        sum += bayer_data[(y-1) * width + x];
                        count++;
                    }
                }
                
                // 检查下方的G
                if (y < height - 1) {
                    if (x % 2 == 1) {
                        sum += bayer_data[(y+1) * width + x];
                        count++;
                    }
                }
                
                // 检查左侧的G
                if (x > 0) {
                    if (y % 2 == 1) {
                        sum += bayer_data[y * width + (x-1)];
                        count++;
                    }
                }
                
                // 检查右侧的G
                if (x < width - 1) {
                    if (y % 2 == 1) {
                        sum += bayer_data[y * width + (x+1)];
                        count++;
                    }
                }
                
                // 如果找不到相邻G，使用当前位置的值
                if (count > 0) {
                    pixel = (uint8_t)(sum / count);
                } else {
                    pixel = bayer_data[idx];
                }
            }
            
            y_plane[idx] = pixel;
        }
    }
    
    // UV平面：设为中性值128
    memset(uv_plane, 128, uv_size);
    
    return 0;
}


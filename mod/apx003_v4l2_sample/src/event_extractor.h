/**
 * @file event_extractor.h
 * @brief 事件提取器 - 从帧数据中提取变化事件
 * @description 通过帧差分算法检测像素变化，生成EventCD事件
 */

#ifndef EVENT_EXTRACTOR_H
#define EVENT_EXTRACTOR_H

#include <stdint.h>
#include "evt2_encoder.h"

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// 配置参数
// ============================================================================

#define EVENT_EXTRACT_DEFAULT_THRESHOLD 15       ///< 默认阈值
#define EVENT_EXTRACT_MIN_THRESHOLD 5            ///< 最小阈值
#define EVENT_EXTRACT_MAX_THRESHOLD 50           ///< 最大阈值
#define EVENT_EXTRACT_ADAPTIVE_MIN_THRESHOLD 8   ///< 自适应最小阈值
#define EVENT_EXTRACT_ADAPTIVE_MAX_THRESHOLD 30  ///< 自适应最大阈值

// ============================================================================
// 数据结构
// ============================================================================

/**
 * @brief 事件提取器配置
 */
typedef struct {
    uint8_t threshold;              ///< 固定阈值（用于基础模式）
    int adaptive_mode;              ///< 是否启用自适应阈值
    uint8_t adaptive_min_threshold; ///< 自适应模式最小阈值
    uint8_t adaptive_max_threshold; ///< 自适应模式最大阈值
    float adaptive_multiplier;      ///< 自适应乘数（相对平均变化）
} EventExtractorConfig_t;

/**
 * @brief 事件提取器统计信息
 */
typedef struct {
    uint64_t total_frames;          ///< 总帧数
    uint64_t total_events;          ///< 总事件数
    uint32_t last_event_count;      ///< 上一帧事件数
    uint8_t last_threshold;         ///< 上一帧使用的阈值
    uint32_t avg_diff;              ///< 平均像素变化量
} EventExtractorStats_t;

// ============================================================================
// 函数声明
// ============================================================================

/**
 * @brief 初始化默认配置
 * @param config 配置指针
 */
void event_extractor_init_config(EventExtractorConfig_t* config);

/**
 * @brief 基础事件提取（固定阈值）
 * @param current_frame 当前帧数据
 * @param prev_frame 前一帧数据
 * @param width 图像宽度
 * @param height 图像高度
 * @param threshold 阈值
 * @param events 输出事件数组
 * @param max_events 最大事件数
 * @param timestamp_us 当前时间戳（微秒）
 * @return 提取的事件数量
 */
uint32_t event_extract_basic(
    const uint8_t* current_frame,
    const uint8_t* prev_frame,
    uint32_t width,
    uint32_t height,
    uint8_t threshold,
    EventCD_t* events,
    uint32_t max_events,
    uint64_t timestamp_us);

/**
 * @brief 自适应事件提取
 * @param current_frame 当前帧数据
 * @param prev_frame 前一帧数据
 * @param width 图像宽度
 * @param height 图像高度
 * @param config 提取器配置
 * @param events 输出事件数组
 * @param max_events 最大事件数
 * @param timestamp_us 当前时间戳（微秒）
 * @param stats 统计信息（可选，可为NULL）
 * @return 提取的事件数量
 */
uint32_t event_extract_adaptive(
    const uint8_t* current_frame,
    const uint8_t* prev_frame,
    uint32_t width,
    uint32_t height,
    const EventExtractorConfig_t* config,
    EventCD_t* events,
    uint32_t max_events,
    uint64_t timestamp_us,
    EventExtractorStats_t* stats);

/**
 * @brief 优化的事件提取（带下采样）
 * @param current_frame 当前帧数据
 * @param prev_frame 前一帧数据
 * @param width 图像宽度
 * @param height 图像高度
 * @param config 提取器配置
 * @param events 输出事件数组
 * @param max_events 最大事件数
 * @param timestamp_us 当前时间戳（微秒）
 * @param downsample_factor 下采样因子（1=无下采样，2=2x2下采样）
 * @param stats 统计信息（可选，可为NULL）
 * @return 提取的事件数量
 */
uint32_t event_extract_optimized(
    const uint8_t* current_frame,
    const uint8_t* prev_frame,
    uint32_t width,
    uint32_t height,
    const EventExtractorConfig_t* config,
    EventCD_t* events,
    uint32_t max_events,
    uint64_t timestamp_us,
    uint32_t downsample_factor,
    EventExtractorStats_t* stats);

/**
 * @brief 计算帧之间的平均差异
 * @param current_frame 当前帧
 * @param prev_frame 前一帧
 * @param width 宽度
 * @param height 高度
 * @return 平均差异值
 */
uint32_t calculate_avg_frame_diff(
    const uint8_t* current_frame,
    const uint8_t* prev_frame,
    uint32_t width,
    uint32_t height);

#ifdef __cplusplus
}
#endif

#endif // EVENT_EXTRACTOR_H


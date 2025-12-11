/**
 * @file event_extractor.c
 * @brief 事件提取器实现
 */

#include "event_extractor.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ============================================================================
// 配置管理
// ============================================================================

void event_extractor_init_config(EventExtractorConfig_t* config) {
    if (!config) return;
    
    config->threshold = EVENT_EXTRACT_DEFAULT_THRESHOLD;
    config->adaptive_mode = 1;  // 默认启用自适应
    config->adaptive_min_threshold = EVENT_EXTRACT_ADAPTIVE_MIN_THRESHOLD;
    config->adaptive_max_threshold = EVENT_EXTRACT_ADAPTIVE_MAX_THRESHOLD;
    config->adaptive_multiplier = 1.5f;  // 1.5倍平均变化量
}

// ============================================================================
// 辅助函数
// ============================================================================

uint32_t calculate_avg_frame_diff(
    const uint8_t* current_frame,
    const uint8_t* prev_frame,
    uint32_t width,
    uint32_t height)
{
    if (!current_frame || !prev_frame) return 0;
    
    uint64_t total_diff = 0;
    uint32_t total_pixels = width * height;
    
    for (uint32_t i = 0; i < total_pixels; i++) {
        int16_t diff = (int16_t)current_frame[i] - (int16_t)prev_frame[i];
        total_diff += (diff > 0) ? diff : -diff;  // abs(diff)
    }
    
    return (uint32_t)(total_diff / total_pixels);
}

// ============================================================================
// 基础事件提取
// ============================================================================

uint32_t event_extract_basic(
    const uint8_t* current_frame,
    const uint8_t* prev_frame,
    uint32_t width,
    uint32_t height,
    uint8_t threshold,
    EventCD_t* events,
    uint32_t max_events,
    uint64_t timestamp_us)
{
    if (!current_frame || !prev_frame || !events || max_events == 0) {
        return 0;
    }
    
    uint32_t event_count = 0;
    
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            if (event_count >= max_events) {
                goto done;  // 事件数组已满
            }
            
            uint32_t idx = y * width + x;
            int16_t diff = (int16_t)current_frame[idx] - (int16_t)prev_frame[idx];
            
            if (diff > threshold || diff < -threshold) {
                events[event_count].x = x;
                events[event_count].y = y;
                events[event_count].p = (diff > 0) ? 1 : 0;
                events[event_count].t = timestamp_us;
                event_count++;
            }
        }
    }
    
done:
    return event_count;
}

// ============================================================================
// 自适应事件提取
// ============================================================================

uint32_t event_extract_adaptive(
    const uint8_t* current_frame,
    const uint8_t* prev_frame,
    uint32_t width,
    uint32_t height,
    const EventExtractorConfig_t* config,
    EventCD_t* events,
    uint32_t max_events,
    uint64_t timestamp_us,
    EventExtractorStats_t* stats)
{
    if (!current_frame || !prev_frame || !config || !events || max_events == 0) {
        return 0;
    }
    
    uint8_t threshold;
    
    if (config->adaptive_mode) {
        // 计算全局平均变化量
        uint32_t avg_diff = calculate_avg_frame_diff(current_frame, prev_frame, width, height);
        
        // 自适应阈值：基础值 + 乘数 × 平均变化
        threshold = config->adaptive_min_threshold + 
                   (uint8_t)(avg_diff * config->adaptive_multiplier);
        
        // 限制阈值范围
        if (threshold < config->adaptive_min_threshold) {
            threshold = config->adaptive_min_threshold;
        }
        if (threshold > config->adaptive_max_threshold) {
            threshold = config->adaptive_max_threshold;
        }
        
        // 更新统计信息
        if (stats) {
            stats->avg_diff = avg_diff;
            stats->last_threshold = threshold;
        }
    } else {
        // 使用固定阈值
        threshold = config->threshold;
        if (stats) {
            stats->last_threshold = threshold;
        }
    }
    
    // 提取事件
    uint32_t event_count = 0;
    
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            if (event_count >= max_events) {
                goto done;
            }
            
            uint32_t idx = y * width + x;
            int16_t diff = (int16_t)current_frame[idx] - (int16_t)prev_frame[idx];
            
            if (diff > threshold || diff < -threshold) {
                events[event_count].x = x;
                events[event_count].y = y;
                events[event_count].p = (diff > 0) ? 1 : 0;
                events[event_count].t = timestamp_us;
                event_count++;
            }
        }
    }
    
done:
    // 更新统计信息
    if (stats) {
        stats->total_frames++;
        stats->total_events += event_count;
        stats->last_event_count = event_count;
    }
    
    return event_count;
}

// ============================================================================
// 优化的事件提取（带下采样）
// ============================================================================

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
    EventExtractorStats_t* stats)
{
    if (!current_frame || !prev_frame || !config || !events || max_events == 0) {
        return 0;
    }
    
    // 下采样因子限制
    if (downsample_factor < 1) downsample_factor = 1;
    if (downsample_factor > 4) downsample_factor = 4;
    
    uint8_t threshold;
    
    if (config->adaptive_mode) {
        // 在下采样后的分辨率上计算平均差异（提高性能）
        uint32_t sample_pixels = (width / downsample_factor) * (height / downsample_factor);
        if (sample_pixels == 0) sample_pixels = 1;
        
        uint64_t total_diff = 0;
        for (uint32_t y = 0; y < height; y += downsample_factor) {
            for (uint32_t x = 0; x < width; x += downsample_factor) {
                uint32_t idx = y * width + x;
                int16_t diff = (int16_t)current_frame[idx] - (int16_t)prev_frame[idx];
                total_diff += (diff > 0) ? diff : -diff;
            }
        }
        
        uint32_t avg_diff = (uint32_t)(total_diff / sample_pixels);
        threshold = config->adaptive_min_threshold + 
                   (uint8_t)(avg_diff * config->adaptive_multiplier);
        
        if (threshold < config->adaptive_min_threshold) {
            threshold = config->adaptive_min_threshold;
        }
        if (threshold > config->adaptive_max_threshold) {
            threshold = config->adaptive_max_threshold;
        }
        
        if (stats) {
            stats->avg_diff = avg_diff;
            stats->last_threshold = threshold;
        }
    } else {
        threshold = config->threshold;
        if (stats) {
            stats->last_threshold = threshold;
        }
    }
    
    // 在下采样分辨率上提取事件
    uint32_t event_count = 0;
    
    for (uint32_t y = 0; y < height; y += downsample_factor) {
        for (uint32_t x = 0; x < width; x += downsample_factor) {
            if (event_count >= max_events) {
                goto done;
            }
            
            uint32_t idx = y * width + x;
            int16_t diff = (int16_t)current_frame[idx] - (int16_t)prev_frame[idx];
            
            if (diff > threshold || diff < -threshold) {
                events[event_count].x = x;
                events[event_count].y = y;
                events[event_count].p = (diff > 0) ? 1 : 0;
                events[event_count].t = timestamp_us;
                event_count++;
            }
        }
    }
    
done:
    if (stats) {
        stats->total_frames++;
        stats->total_events += event_count;
        stats->last_event_count = event_count;
    }
    
    return event_count;
}


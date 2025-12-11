/**
 * @file evt2_encoder.c
 * @brief EVT2事件编码器实现
 * @reference shimetapi_hybrid_vision_toolkit-main/src/hv_evt2_codec.cpp
 */

#include "evt2_encoder.h"
#include <stdio.h>
#include <sys/time.h>

// ============================================================================
// 编码器实现
// ============================================================================

int evt2_convert_events(
    const EventCD_t* events,
    uint32_t event_count,
    uint8_t* output_buffer,
    uint32_t output_buffer_size,
    EventTimeEncoder_t* time_encoder)
{
    if (!events || !output_buffer || !time_encoder || event_count == 0) {
        return 0;
    }
    
    RawEvent_t raw_event;
    uint32_t output_idx = 0;
    
    // 1. 添加初始TimeHigh事件
    evt2_encode_time_high(time_encoder, &raw_event);
    if (output_idx + sizeof(RawEvent_t) > output_buffer_size) {
        fprintf(stderr, "[EVT2] Output buffer too small for initial TimeHigh event\n");
        return -1;
    }
    memcpy(output_buffer + output_idx, &raw_event.data, sizeof(RawEvent_t));
    output_idx += sizeof(RawEvent_t);
    
    // 2. 编码所有事件
    for (uint32_t i = 0; i < event_count; i++) {
        // 检查是否需要插入TimeHigh事件
        while (events[i].t >= evt2_get_next_time_high(time_encoder)) {
            evt2_encode_time_high(time_encoder, &raw_event);
            if (output_idx + sizeof(RawEvent_t) > output_buffer_size) {
                fprintf(stderr, "[EVT2] Output buffer overflow at event %u (TimeHigh)\n", i);
                return -1;
            }
            memcpy(output_buffer + output_idx, &raw_event.data, sizeof(RawEvent_t));
            output_idx += sizeof(RawEvent_t);
        }
        
        // 编码CD事件
        evt2_encode_cd_event(&events[i], &raw_event);
        if (output_idx + sizeof(RawEvent_t) > output_buffer_size) {
            fprintf(stderr, "[EVT2] Output buffer overflow at event %u (CD)\n", i);
            return -1;
        }
        memcpy(output_buffer + output_idx, &raw_event.data, sizeof(RawEvent_t));
        output_idx += sizeof(RawEvent_t);
    }
    
    return output_idx;
}

// ============================================================================
// 解码器实现
// ============================================================================

int evt2_decode(
    EVT2Decoder_t* decoder,
    const uint8_t* evt2_data,
    uint32_t data_size,
    EventCD_t* events,
    uint32_t max_events)
{
    if (!decoder || !evt2_data || !events || data_size == 0 || max_events == 0) {
        return 0;
    }
    
    uint32_t event_count = 0;
    uint32_t num_words = data_size / sizeof(RawEvent_t);
    const uint32_t* words = (const uint32_t*)evt2_data;
    
    for (uint32_t i = 0; i < num_words; i++) {
        uint32_t word = words[i];
        uint8_t type = word & 0x0F;
        
        switch (type) {
            case EVT2_TIME_HIGH: {
                // TimeHigh事件：type在高4位，timestamp_high在低28位
                uint32_t timestamp_high = (word & 0x0FFFFFFF);
                uint64_t new_time_base = ((uint64_t)timestamp_high) << EVT2_N_LOWER_BITS_TH;
                
                // 处理时间循环（参考hv_evt2_codec.cpp:142-160）
                static const uint64_t MaxTimestampBase = (((uint64_t)1 << 28) - 1) << 6;
                static const uint64_t TimeLoop = MaxTimestampBase + (1 << 6);
                static const uint64_t LoopThreshold = (10 << 6);
                
                new_time_base += decoder->n_time_high_loop * TimeLoop;
                
                if ((decoder->current_time_base > new_time_base) &&
                    (decoder->current_time_base - new_time_base >= MaxTimestampBase - LoopThreshold)) {
                    // TimeHigh循环检测
                    new_time_base += TimeLoop;
                    decoder->n_time_high_loop++;
                }
                
                decoder->current_time_base = new_time_base;
                decoder->first_time_base_set = 1;
                break;
            }
            
            case EVT2_CD_OFF:
            case EVT2_CD_ON: {
                // CD事件
                if (!decoder->first_time_base_set) {
                    // 跳过未设置时间基准的事件
                    continue;
                }
                
                if (event_count >= max_events) {
                    fprintf(stderr, "[EVT2] Event buffer full, decoded %u events\n", event_count);
                    return event_count;
                }
                
                // 位布局（与参考一致）：
                // bits [31-28] = type
                // bits [27-22] = timestamp(6)
                // bits [21-11] = x
                // bits [10-0]  = y
                uint32_t type_bits = (word >> 28) & 0x0F;
                if (type_bits != EVT2_CD_OFF && type_bits != EVT2_CD_ON) {
                    continue;
                }
                
                uint32_t timestamp_low = (word >> 22) & 0x3F;
                uint32_t x = (word >> 11) & 0x7FF;
                uint32_t y = (word) & 0x7FF;
                
                // 直接使用解码后的坐标（不还原）
                // 原因：发送端已将4096×512缩放到2048×512进行编码
                events[event_count].x = x;  // 2048范围
                events[event_count].y = y;  // 512范围
                events[event_count].p = (type_bits == EVT2_CD_ON) ? 1 : 0;
                events[event_count].t = decoder->current_time_base + timestamp_low;
                
                // 调试输出：前几帧的前几个事件
                static uint32_t debug_frame_count = 0;
                static uint32_t debug_event_count = 0;
                if (decoder->first_time_base_set && debug_frame_count < 3 && debug_event_count < 5) {
                    fprintf(stderr, "[RECV DEBUG] Decoded event: x=%u, y=%u, p=%u, word=0x%08X\n",
                            x, y, events[event_count].p, word);
                    debug_event_count++;
                    if (debug_event_count >= 5) {
                        debug_event_count = 0;
                        debug_frame_count++;
                    }
                }
                
                event_count++;
                break;
            }
            
            case EVT2_EXT_TRIGGER:
                // 外部触发事件（暂不处理）
                break;
                
            default:
                // 未知事件类型
                break;
        }
    }
    
    return event_count;
}

// ============================================================================
// 辅助函数
// ============================================================================

uint64_t evt2_get_timestamp_us(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000000UL + (uint64_t)tv.tv_usec;
}


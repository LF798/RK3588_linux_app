/**
 * @file evt2_encoder.h
 * @brief EVT2事件编码器 - 移植自shimetapi_hybrid_vision_toolkit
 * @description 将EventCD事件数组编码为EVT2二进制格式
 * @reference shimetapi_hybrid_vision_toolkit-main/include/hv_evt2_codec.h
 */

#ifndef EVT2_ENCODER_H
#define EVT2_ENCODER_H

#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// 数据结构定义
// ============================================================================

/**
 * @brief 事件数据结构（Change Detection Event）
 */
typedef struct {
    uint16_t x;      ///< X坐标 (0-2047)
    uint16_t y;      ///< Y坐标 (0-2047)
    uint8_t p;       ///< 极性：1=ON(亮度增加), 0=OFF(亮度减少)
    uint64_t t;      ///< 时间戳（微秒）
} EventCD_t;

/**
 * @brief EVT2原始事件（32位字）
 */
typedef struct {
    uint32_t data;   ///< 32位原始数据
} RawEvent_t;

/**
 * @brief EVT2事件类型
 */
typedef enum {
    EVT2_CD_OFF        = 0x00,  ///< OFF事件（亮度减少）
    EVT2_CD_ON         = 0x01,  ///< ON事件（亮度增加）
    EVT2_TIME_HIGH     = 0x08,  ///< 时间高位事件
    EVT2_EXT_TRIGGER   = 0x0A   ///< 外部触发事件
} EVT2_EventType_t;

/**
 * @brief EVT2时间编码器
 */
typedef struct {
    uint64_t time_high_base;   ///< 当前时间高位基准（微秒）
    uint64_t next_time_high;   ///< 下一个TimeHigh事件的时间（微秒）
} EventTimeEncoder_t;

/**
 * @brief EVT2解码器
 */
typedef struct {
    uint64_t current_time_base;  ///< 当前时间基准（微秒）
    int first_time_base_set;     ///< 是否已设置第一个时间基准
    uint32_t n_time_high_loop;   ///< TimeHigh循环计数
} EVT2Decoder_t;

// ============================================================================
// 编码器常量（参考shimetapi实现）
// ============================================================================

#define EVT2_N_LOWER_BITS_TH 6                      ///< 时间戳低位数
#define EVT2_REDUNDANCY_FACTOR 4                    ///< 冗余因子
#define EVT2_TH_STEP (1UL << EVT2_N_LOWER_BITS_TH)  ///< 64微秒
#define EVT2_TH_NEXT_STEP (EVT2_TH_STEP / EVT2_REDUNDANCY_FACTOR)  ///< 16微秒

// ============================================================================
// 编码器函数
// ============================================================================

/**
 * @brief 初始化时间编码器
 * @param encoder 编码器指针
 * @param base_time 基准时间（微秒）
 */
static inline void evt2_time_encoder_init(EventTimeEncoder_t* encoder, uint64_t base_time) {
    encoder->time_high_base = (base_time / EVT2_TH_NEXT_STEP) * EVT2_TH_NEXT_STEP;
    encoder->next_time_high = encoder->time_high_base + EVT2_TH_NEXT_STEP;
}

/**
 * @brief 重置时间编码器
 * @param encoder 编码器指针
 * @param base_time 新的基准时间（微秒）
 */
static inline void evt2_time_encoder_reset(EventTimeEncoder_t* encoder, uint64_t base_time) {
    evt2_time_encoder_init(encoder, base_time);
}

/**
 * @brief 编码TimeHigh事件
 * @param encoder 编码器指针
 * @param raw_event 输出的原始事件
 *
 * 注意：参考 hv_evt2_codec 的位字段布局，type 位于最高4位（bits 28-31），
 * timestamp_high 占用低28位（bits 0-27）。
 */
static inline void evt2_encode_time_high(EventTimeEncoder_t* encoder, RawEvent_t* raw_event) {
    uint32_t timestamp_high = (encoder->time_high_base >> EVT2_N_LOWER_BITS_TH) & 0x0FFFFFFF;
    raw_event->data = (EVT2_TIME_HIGH << 28) | timestamp_high;
    encoder->time_high_base += EVT2_TH_NEXT_STEP;
    encoder->next_time_high = encoder->time_high_base + EVT2_TH_NEXT_STEP;
}

/**
 * @brief 获取下一个TimeHigh事件的时间
 * @param encoder 编码器指针
 * @return 下一个TimeHigh事件的时间戳（微秒）
 */
static inline uint64_t evt2_get_next_time_high(const EventTimeEncoder_t* encoder) {
    return encoder->next_time_high;
}

/**
 * @brief 编码CD事件
 * @param event 事件指针
 * @param raw_event 输出的原始事件
 *
 * 参考 hv_evt2_codec 的位字段布局（小端 GCC 实际打包）：
 * bits [31-28] = type
 * bits [27-22] = timestamp(6)
 * bits [21-11] = x(11)
 * bits [10-0]  = y(11)
 */
static inline void evt2_encode_cd_event(const EventCD_t* event, RawEvent_t* raw_event) {
    // 确保坐标在有效范围内（11位 = 0-2047）
    uint32_t x = event->x & 0x7FF;              // 11位，最大2047
    uint32_t y = event->y & 0x7FF;              // 11位，最大2047
    uint32_t timestamp_low = event->t & 0x3F;   // 低6位（0-63）
    uint32_t type = event->p ? EVT2_CD_ON : EVT2_CD_OFF;
    
    // 位布局与参考实现保持一致
    raw_event->data = (type << 28) | (timestamp_low << 22) | (x << 11) | y;
    
    // 调试：检查坐标是否超出范围
    #ifdef DEBUG_EVT2_ENCODE
    if (event->x > 2047 || event->y > 2047) {
        fprintf(stderr, "[EVT2] Warning: Coordinate out of range: x=%u, y=%u (max=2047)\n", 
                event->x, event->y);
    }
    #endif
}

/**
 * @brief 将EventCD数组转换为EVT2格式
 * @param events 输入事件数组
 * @param event_count 事件数量
 * @param output_buffer 输出缓冲区
 * @param output_buffer_size 输出缓冲区大小（字节）
 * @param time_encoder 时间编码器
 * @return 实际写入的字节数，失败返回-1
 * @reference hv_evt2_codec.cpp:317-355
 */
int evt2_convert_events(
    const EventCD_t* events,
    uint32_t event_count,
    uint8_t* output_buffer,
    uint32_t output_buffer_size,
    EventTimeEncoder_t* time_encoder);

// ============================================================================
// 解码器函数
// ============================================================================

/**
 * @brief 初始化解码器
 * @param decoder 解码器指针
 */
static inline void evt2_decoder_init(EVT2Decoder_t* decoder) {
    decoder->current_time_base = 0;
    decoder->first_time_base_set = 0;
    decoder->n_time_high_loop = 0;
}

/**
 * @brief 重置解码器
 * @param decoder 解码器指针
 */
static inline void evt2_decoder_reset(EVT2Decoder_t* decoder) {
    evt2_decoder_init(decoder);
}

/**
 * @brief 解码EVT2数据
 * @param decoder 解码器指针
 * @param evt2_data EVT2格式数据
 * @param data_size 数据大小（字节）
 * @param events 输出事件数组
 * @param max_events 最大事件数
 * @return 解码的事件数量，失败返回-1
 * @reference hv_evt2_codec.cpp:67-177
 */
int evt2_decode(
    EVT2Decoder_t* decoder,
    const uint8_t* evt2_data,
    uint32_t data_size,
    EventCD_t* events,
    uint32_t max_events);

// ============================================================================
// 辅助函数
// ============================================================================

/**
 * @brief 获取当前时间戳（微秒）
 * @return 当前时间戳
 */
uint64_t evt2_get_timestamp_us(void);

#ifdef __cplusplus
}
#endif

#endif // EVT2_ENCODER_H


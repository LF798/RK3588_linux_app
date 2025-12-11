/**
 * @file evt2_network_raw_events.h
 * @brief 原始事件数组网络传输层 - 发送EventCD数组，接收端编码为EVT2
 * @description 方案2：发送端只提取事件，不编码；接收端接收后进行EVT2编码
 */

#ifndef EVT2_NETWORK_RAW_EVENTS_H
#define EVT2_NETWORK_RAW_EVENTS_H

#include <stdint.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include "evt2_encoder.h"  // 使用EventCD_t定义

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// 协议常量
// ============================================================================

#define RAW_EVENTS_PACKET_MAGIC 0x52415745  ///< "RAWE"魔数（Raw Events）
#define RAW_EVENTS_MAX_EVENTS_PER_PACKET (50000)  ///< 单包最大事件数
#define RAW_EVENTS_SEND_BUFFER_SIZE (2 * 1024 * 1024)  ///< 发送缓冲区2MB
#define RAW_EVENTS_RECV_BUFFER_SIZE (4 * 1024 * 1024)  ///< 接收缓冲区4MB

// RTP相关常量（可选）
#define RTP_VERSION 2
#define RTP_RAW_EVENTS_PAYLOAD_TYPE 97  ///< 原始事件负载类型（与EVT2不同）
#define RTP_HEADER_SIZE 12
#define RTP_CLOCK_RATE 90000

// ============================================================================
// 数据结构
// ============================================================================

/**
 * @brief RTP包头（12字节，RFC 3550）
 */
typedef struct __attribute__((packed)) {
    uint8_t  version:2;
    uint8_t  padding:1;
    uint8_t  extension:1;
    uint8_t  cc:4;
    uint8_t  marker:1;
    uint8_t  pt:7;
    uint16_t sequence;
    uint32_t timestamp;
    uint32_t ssrc;
} RTPHeader_t;

/**
 * @brief 原始事件数据包头
 */
typedef struct __attribute__((packed)) {
    uint32_t magic;         ///< 魔数：0x52415745 ("RAWE")
    uint32_t frame_id;      ///< 帧序号
    uint32_t event_count;   ///< 事件数量
    uint64_t timestamp_us;  ///< 帧时间戳（微秒）
    uint32_t width;         ///< 图像宽度（用于坐标范围验证）
    uint32_t height;        ///< 图像高度
    uint32_t crc32;         ///< CRC32校验和（仅包头，不含事件数据）
} RawEventsPacketHeader_t;

/**
 * @brief 原始事件发送器
 */
typedef struct {
    int socket_fd;
    struct sockaddr_in dest_addr;
    uint64_t total_packets;
    uint64_t total_bytes;
    uint64_t total_events;
    uint64_t failed_packets;
    // RTP相关
    int use_rtp;
    uint16_t rtp_sequence;
    uint32_t rtp_ssrc;
    uint32_t rtp_timestamp_base;
    // 分片控制
    int enable_fragmentation;
} RawEventsSender_t;

/**
 * @brief 原始事件接收器
 */
typedef struct {
    int socket_fd;
    struct sockaddr_in local_addr;
    uint64_t total_packets;
    uint64_t total_bytes;
    uint64_t total_events;
    uint64_t failed_packets;
    uint32_t last_frame_id;
    uint32_t lost_frames;
    // RTP相关
    int use_rtp;
    uint16_t rtp_expected_sequence;
    uint32_t rtp_ssrc;
    uint32_t rtp_lost_packets;
    uint32_t rtp_out_of_order;
} RawEventsReceiver_t;

/**
 * @brief 网络统计信息
 */
typedef struct {
    uint64_t total_packets;
    uint64_t total_bytes;
    uint64_t total_events;
    uint64_t failed_packets;
    uint32_t lost_frames;
    double success_rate;
    double avg_events_per_packet;
} RawEventsNetworkStats_t;

// ============================================================================
// CRC32计算（复用evt2_network.c的实现）
// ============================================================================

uint32_t raw_events_crc32(const uint8_t* data, uint32_t length);

// ============================================================================
// 发送器函数
// ============================================================================

/**
 * @brief 初始化原始事件发送器
 * @param sender 发送器指针
 * @param dest_ip 目标IP地址
 * @param dest_port 目标端口
 * @param use_rtp 是否使用RTP封装
 * @param enable_fragmentation 是否启用分片
 * @return 0成功，-1失败
 */
int raw_events_sender_init(RawEventsSender_t* sender, const char* dest_ip, 
                           uint16_t dest_port, int use_rtp, int enable_fragmentation);

/**
 * @brief 发送原始事件数组
 * @param sender 发送器指针
 * @param frame_id 帧序号
 * @param timestamp_us 时间戳（微秒）
 * @param width 图像宽度
 * @param height 图像高度
 * @param events 事件数组
 * @param event_count 事件数量
 * @return 0成功，-1失败
 */
int raw_events_send(
    RawEventsSender_t* sender,
    uint32_t frame_id,
    uint64_t timestamp_us,
    uint32_t width,
    uint32_t height,
    const EventCD_t* events,
    uint32_t event_count);

/**
 * @brief 获取发送器统计信息
 */
void raw_events_sender_get_stats(const RawEventsSender_t* sender, 
                                 RawEventsNetworkStats_t* stats);

/**
 * @brief 关闭发送器
 */
void raw_events_sender_close(RawEventsSender_t* sender);

// ============================================================================
// 接收器函数
// ============================================================================

/**
 * @brief 初始化原始事件接收器
 * @param receiver 接收器指针
 * @param local_port 本地监听端口
 * @param use_rtp 是否使用RTP解析
 * @return 0成功，-1失败
 */
int raw_events_receiver_init(RawEventsReceiver_t* receiver, 
                             uint16_t local_port, int use_rtp);

/**
 * @brief 接收原始事件数组
 * @param receiver 接收器指针
 * @param header 包头输出
 * @param events 事件数组输出缓冲区
 * @param max_events 最大事件数
 * @param timeout_ms 超时时间（毫秒，0表示阻塞）
 * @return 实际接收的事件数量，-1失败
 */
int raw_events_receive(
    RawEventsReceiver_t* receiver,
    RawEventsPacketHeader_t* header,
    EventCD_t* events,
    uint32_t max_events,
    int timeout_ms);

/**
 * @brief 获取接收器统计信息
 */
void raw_events_receiver_get_stats(const RawEventsReceiver_t* receiver,
                                   RawEventsNetworkStats_t* stats);

/**
 * @brief 关闭接收器
 */
void raw_events_receiver_close(RawEventsReceiver_t* receiver);

#ifdef __cplusplus
}
#endif

#endif // EVT2_NETWORK_RAW_EVENTS_H


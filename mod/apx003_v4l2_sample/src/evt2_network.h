/**
 * @file evt2_network.h
 * @brief EVT2网络传输层 - UDP/RTP传输协议
 * @description 封装EVT2数据包的网络传输，支持CRC校验和RTP封装
 */

#ifndef EVT2_NETWORK_H
#define EVT2_NETWORK_H

#include <stdint.h>
#include <sys/socket.h>
#include <netinet/in.h>

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// 协议常量
// ============================================================================

#define EVT2_PACKET_MAGIC 0x45565432  ///< "EVT2"魔数
#define EVT2_MAX_PAYLOAD_SIZE (1024 * 1024)  ///< 最大负载1MB（逻辑上）
#define EVT2_SEND_BUFFER_SIZE (2 * 1024 * 1024)  ///< 发送缓冲区2MB
#define EVT2_RECV_BUFFER_SIZE (4 * 1024 * 1024)  ///< 接收缓冲区4MB
#define EVT2_UDP_MAX_PACKET_SIZE 65536  ///< UDP最大包大小（理论）
#define EVT2_SAFE_MTU_SIZE 8192  ///< 安全的MTU大小（8KB，避免分片）
#define EVT2_MAX_FRAGMENTS 128   ///< 最大分片数

// RTP相关常量
#define RTP_VERSION 2            ///< RTP版本号
#define RTP_EVT2_PAYLOAD_TYPE 96 ///< EVT2负载类型（动态类型）
#define RTP_HEADER_SIZE 12       ///< RTP头大小（字节）
#define RTP_CLOCK_RATE 90000     ///< RTP时钟频率（90kHz，与视频流同步）

// ============================================================================
// 数据结构
// ============================================================================

/**
 * @brief RTP包头（12字节，RFC 3550）
 */
typedef struct __attribute__((packed)) {
    uint8_t  version:2;      ///< RTP版本（通常为2）
    uint8_t  padding:1;      ///< 填充标志
    uint8_t  extension:1;    ///< 扩展标志
    uint8_t  cc:4;           ///< CSRC计数
    uint8_t  marker:1;       ///< 标记位（1=帧结束，最后分片）
    uint8_t  pt:7;           ///< 负载类型（Payload Type）
    uint16_t sequence;       ///< 序列号（网络字节序）
    uint32_t timestamp;      ///< 时间戳（90kHz时钟，网络字节序）
    uint32_t ssrc;           ///< 同步源标识（网络字节序）
} RTPHeader_t;

/**
 * @brief EVT2数据包头（32字节，支持分片）
 */
typedef struct __attribute__((packed)) {
    uint32_t magic;         ///< 魔数：0x45565432 ("EVT2")
    uint32_t frame_id;      ///< 帧序号
    uint32_t event_count;   ///< 事件数量（总事件数）
    uint64_t timestamp_us;  ///< 帧时间戳（微秒）
    uint32_t payload_size;  ///< 本分片负载大小（字节）
    uint32_t total_size;    ///< 总负载大小（所有分片）
    uint16_t frag_index;    ///< 分片索引（从0开始）
    uint16_t frag_count;    ///< 总分片数
    uint32_t crc32;         ///< CRC32校验和
} EVT2PacketHeader_t;

/**
 * @brief UDP发送器（支持RTP封装）
 */
typedef struct {
    int socket_fd;                  ///< Socket文件描述符
    struct sockaddr_in dest_addr;   ///< 目标地址
    uint64_t total_packets;         ///< 总发送包数
    uint64_t total_bytes;           ///< 总发送字节数
    uint64_t failed_packets;        ///< 失败包数
    // RTP相关
    int use_rtp;                    ///< 是否使用RTP封装（1=是，0=否）
    uint16_t rtp_sequence;          ///< RTP序列号（主机字节序）
    uint32_t rtp_ssrc;              ///< RTP同步源标识
    uint32_t rtp_timestamp_base;    ///< RTP时间戳基准（90kHz）
    // 分片控制
    int enable_fragmentation;       ///< 是否启用分片（1=是，0=否，不分片时直接发送整个数据包）
} UDPSender_t;

/**
 * @brief UDP接收器（支持RTP解析）
 */
typedef struct {
    int socket_fd;                  ///< Socket文件描述符
    struct sockaddr_in local_addr;  ///< 本地地址
    uint64_t total_packets;         ///< 总接收包数
    uint64_t total_bytes;           ///< 总接收字节数
    uint64_t failed_packets;        ///< 失败包数（CRC错误等）
    uint32_t last_frame_id;         ///< 最后接收的帧ID
    uint32_t lost_frames;           ///< 丢失帧数
    // RTP相关
    int use_rtp;                    ///< 是否使用RTP解析（1=是，0=否）
    uint16_t rtp_expected_sequence; ///< 期望的RTP序列号（主机字节序）
    uint32_t rtp_ssrc;              ///< RTP同步源标识（用于验证）
    uint32_t rtp_lost_packets;      ///< RTP丢包数（通过序列号检测）
    uint32_t rtp_out_of_order;      ///< RTP乱序包数
} UDPReceiver_t;

/**
 * @brief 网络统计信息
 */
typedef struct {
    uint64_t total_packets;     ///< 总包数
    uint64_t total_bytes;       ///< 总字节数
    uint64_t failed_packets;    ///< 失败包数
    uint32_t lost_frames;       ///< 丢失帧数
    double success_rate;        ///< 成功率（%）
} NetworkStats_t;

// ============================================================================
// CRC32计算
// ============================================================================

/**
 * @brief 计算CRC32校验和
 * @param data 数据指针
 * @param length 数据长度
 * @return CRC32值
 */
uint32_t evt2_crc32(const uint8_t* data, uint32_t length);

// ============================================================================
// UDP发送器
// ============================================================================

/**
 * @brief 初始化UDP发送器
 * @param sender 发送器指针
 * @param dest_ip 目标IP地址
 * @param dest_port 目标端口
 * @param use_rtp 是否使用RTP封装（1=是，0=否）
 * @param enable_fragmentation 是否启用分片（1=是，0=否，不分片时直接发送整个数据包）
 * @return 0成功，-1失败
 */
int udp_sender_init(UDPSender_t* sender, const char* dest_ip, uint16_t dest_port, 
                    int use_rtp, int enable_fragmentation);

/**
 * @brief 发送EVT2数据包
 * @param sender 发送器指针
 * @param frame_id 帧序号
 * @param event_count 事件数量
 * @param timestamp_us 时间戳（微秒）
 * @param evt2_data EVT2格式数据
 * @param evt2_data_size 数据大小（字节）
 * @return 0成功，-1失败
 */
int udp_send_evt2_packet(
    UDPSender_t* sender,
    uint32_t frame_id,
    uint32_t event_count,
    uint64_t timestamp_us,
    const uint8_t* evt2_data,
    uint32_t evt2_data_size);

/**
 * @brief 获取发送器统计信息
 * @param sender 发送器指针
 * @param stats 统计信息输出
 */
void udp_sender_get_stats(const UDPSender_t* sender, NetworkStats_t* stats);

/**
 * @brief 关闭UDP发送器
 * @param sender 发送器指针
 */
void udp_sender_close(UDPSender_t* sender);

// ============================================================================
// UDP接收器
// ============================================================================

/**
 * @brief 初始化UDP接收器
 * @param receiver 接收器指针
 * @param local_port 本地监听端口
 * @param use_rtp 是否使用RTP解析（1=是，0=否）
 * @return 0成功，-1失败
 */
int udp_receiver_init(UDPReceiver_t* receiver, uint16_t local_port, int use_rtp);

/**
 * @brief 接收EVT2数据包
 * @param receiver 接收器指针
 * @param header 包头输出
 * @param evt2_data 数据缓冲区
 * @param max_data_size 最大数据大小
 * @param timeout_ms 超时时间（毫秒，0表示阻塞）
 * @return 实际接收的负载字节数，-1失败
 */
int udp_receive_evt2_packet(
    UDPReceiver_t* receiver,
    EVT2PacketHeader_t* header,
    uint8_t* evt2_data,
    uint32_t max_data_size,
    int timeout_ms);

/**
 * @brief 获取接收器统计信息
 * @param receiver 接收器指针
 * @param stats 统计信息输出
 */
void udp_receiver_get_stats(const UDPReceiver_t* receiver, NetworkStats_t* stats);

/**
 * @brief 关闭UDP接收器
 * @param receiver 接收器指针
 */
void udp_receiver_close(UDPReceiver_t* receiver);

#ifdef __cplusplus
}
#endif

#endif // EVT2_NETWORK_H


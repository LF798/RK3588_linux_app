/**
 * @file evt2_network_tcp.h
 * @brief EVT2 TCP网络传输模块（可靠传输版本）
 * 
 * 功能：
 * - TCP连接建立和管理
 * - EVT2数据包的可靠传输
 * - 自动重连机制
 * - 大数据包分片传输
 * 
 * 对比UDP版本：
 * - 优点：100%可靠传输，无丢包
 * - 缺点：延迟稍高（增加约5-10ms）
 */

#ifndef EVT2_NETWORK_TCP_H
#define EVT2_NETWORK_TCP_H

#include <stdint.h>
#include <netinet/in.h>

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// 常量定义
// ============================================================================

#define EVT2_MAX_PAYLOAD_SIZE (2 * 1024 * 1024)  ///< 最大负载2MB

// ============================================================================
// 数据结构
// ============================================================================

/**
 * @brief EVT2数据包头（TCP版本）
 * 
 * TCP是流式协议，需要包头标识数据包边界
 */
typedef struct {
    uint32_t magic;         ///< 魔数 "EVT2" (0x45565432)
    uint32_t frame_id;      ///< 帧ID
    uint32_t event_count;   ///< 事件数量
    uint64_t timestamp_us;  ///< 时间戳（微秒）
    uint32_t payload_size;  ///< 有效载荷大小（字节）
    uint32_t crc32;         ///< CRC32校验和
} __attribute__((packed)) EVT2TCPPacketHeader_t;

/**
 * @brief TCP发送端上下文
 */
typedef struct {
    int sockfd;                  ///< 套接字
    struct sockaddr_in addr;     ///< 目标地址
    int connected;               ///< 连接状态
    uint64_t total_bytes_sent;   ///< 总发送字节数
    uint64_t total_packets_sent; ///< 总发送包数
} EVT2TCPSender_t;

/**
 * @brief TCP接收端上下文
 */
typedef struct {
    int listen_fd;               ///< 监听套接字
    int client_fd;               ///< 客户端套接字
    struct sockaddr_in addr;     ///< 绑定地址
    uint16_t port;               ///< 监听端口
    uint64_t total_bytes_recv;   ///< 总接收字节数
    uint64_t total_packets_recv; ///< 总接收包数
} EVT2TCPReceiver_t;

// ============================================================================
// 发送端API
// ============================================================================

/**
 * @brief 初始化TCP发送端
 * 
 * @param sender 发送端上下文
 * @param dest_ip 目标IP地址
 * @param dest_port 目标端口
 * @return 0成功，-1失败
 */
int evt2_tcp_sender_init(EVT2TCPSender_t *sender, 
                         const char *dest_ip, 
                         uint16_t dest_port);

/**
 * @brief 连接到接收端
 * 
 * @param sender 发送端上下文
 * @return 0成功，-1失败
 */
int evt2_tcp_sender_connect(EVT2TCPSender_t *sender);

/**
 * @brief 发送EVT2数据包
 * 
 * @param sender 发送端上下文
 * @param frame_id 帧ID
 * @param event_count 事件数量
 * @param timestamp_us 时间戳
 * @param evt2_data EVT2编码数据
 * @param data_size 数据大小
 * @return 发送字节数（成功），-1失败
 */
int evt2_tcp_send_packet(EVT2TCPSender_t *sender,
                         uint32_t frame_id,
                         uint32_t event_count,
                         uint64_t timestamp_us,
                         const uint8_t *evt2_data,
                         uint32_t data_size);

/**
 * @brief 关闭发送端
 * 
 * @param sender 发送端上下文
 */
void evt2_tcp_sender_close(EVT2TCPSender_t *sender);

// ============================================================================
// 接收端API
// ============================================================================

/**
 * @brief 初始化TCP接收端
 * 
 * @param receiver 接收端上下文
 * @param port 监听端口
 * @return 0成功，-1失败
 */
int evt2_tcp_receiver_init(EVT2TCPReceiver_t *receiver, uint16_t port);

/**
 * @brief 等待客户端连接（阻塞）
 * 
 * @param receiver 接收端上下文
 * @param timeout_sec 超时时间（秒），0表示无限等待
 * @return 0成功，-1失败或超时
 */
int evt2_tcp_receiver_accept(EVT2TCPReceiver_t *receiver, int timeout_sec);

/**
 * @brief 接收EVT2数据包
 * 
 * @param receiver 接收端上下文
 * @param header 接收到的包头（输出）
 * @param buffer 接收缓冲区
 * @param buffer_size 缓冲区大小
 * @param timeout_ms 超时时间（毫秒），0表示阻塞
 * @return 接收到的有效载荷大小（成功），-1失败，-2超时，-3客户端断开
 */
int evt2_tcp_receive_packet(EVT2TCPReceiver_t *receiver,
                            EVT2TCPPacketHeader_t *header,
                            uint8_t *buffer,
                            uint32_t buffer_size,
                            int timeout_ms);

/**
 * @brief 关闭接收端
 * 
 * @param receiver 接收端上下文
 */
void evt2_tcp_receiver_close(EVT2TCPReceiver_t *receiver);

// ============================================================================
// 工具函数
// ============================================================================

/**
 * @brief 计算CRC32校验和
 * 
 * @param data 数据指针
 * @param length 数据长度
 * @return CRC32值
 */
uint32_t evt2_tcp_crc32(const uint8_t *data, uint32_t length);

/**
 * @brief 检查TCP连接状态
 * 
 * @param sockfd 套接字
 * @return 1连接正常，0断开
 */
int evt2_tcp_is_connected(int sockfd);

#ifdef __cplusplus
}
#endif

#endif // EVT2_NETWORK_TCP_H


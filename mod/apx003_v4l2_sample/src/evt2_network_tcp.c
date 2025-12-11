/**
 * @file evt2_network_tcp.c
 * @brief EVT2 TCP网络传输实现
 */

#include "evt2_network_tcp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <arpa/inet.h>
#include <netinet/tcp.h>  // For TCP_NODELAY
#include <fcntl.h>

#define EVT2_TCP_MAGIC 0x45565432  // "EVT2"
#define TCP_SEND_BUFFER_SIZE (16*1024*1024)  // 16MB发送缓冲区
#define TCP_RECV_BUFFER_SIZE (16*1024*1024)  // 16MB接收缓冲区

// ============================================================================
// CRC32实现（同UDP版本）
// ============================================================================

static const uint32_t crc32_table[256] = {
    0x00000000, 0x77073096, 0xee0e612c, 0x990951ba, 0x076dc419, 0x706af48f,
    0xe963a535, 0x9e6495a3, 0x0edb8832, 0x79dcb8a4, 0xe0d5e91e, 0x97d2d988,
    0x09b64c2b, 0x7eb17cbd, 0xe7b82d07, 0x90bf1d91, 0x1db71064, 0x6ab020f2,
    0xf3b97148, 0x84be41de, 0x1adad47d, 0x6ddde4eb, 0xf4d4b551, 0x83d385c7,
    0x136c9856, 0x646ba8c0, 0xfd62f97a, 0x8a65c9ec, 0x14015c4f, 0x63066cd9,
    0xfa0f3d63, 0x8d080df5, 0x3b6e20c8, 0x4c69105e, 0xd56041e4, 0xa2677172,
    0x3c03e4d1, 0x4b04d447, 0xd20d85fd, 0xa50ab56b, 0x35b5a8fa, 0x42b2986c,
    0xdbbbc9d6, 0xacbcf940, 0x32d86ce3, 0x45df5c75, 0xdcd60dcf, 0xabd13d59,
    0x26d930ac, 0x51de003a, 0xc8d75180, 0xbfd06116, 0x21b4f4b5, 0x56b3c423,
    0xcfba9599, 0xb8bda50f, 0x2802b89e, 0x5f058808, 0xc60cd9b2, 0xb10be924,
    0x2f6f7c87, 0x58684c11, 0xc1611dab, 0xb6662d3d, 0x76dc4190, 0x01db7106,
    0x98d220bc, 0xefd5102a, 0x71b18589, 0x06b6b51f, 0x9fbfe4a5, 0xe8b8d433,
    0x7807c9a2, 0x0f00f934, 0x9609a88e, 0xe10e9818, 0x7f6a0dbb, 0x086d3d2d,
    0x91646c97, 0xe6635c01, 0x6b6b51f4, 0x1c6c6162, 0x856530d8, 0xf262004e,
    0x6c0695ed, 0x1b01a57b, 0x8208f4c1, 0xf50fc457, 0x65b0d9c6, 0x12b7e950,
    0x8bbeb8ea, 0xfcb9887c, 0x62dd1ddf, 0x15da2d49, 0x8cd37cf3, 0xfbd44c65,
    0x4db26158, 0x3ab551ce, 0xa3bc0074, 0xd4bb30e2, 0x4adfa541, 0x3dd895d7,
    0xa4d1c46d, 0xd3d6f4fb, 0x4369e96a, 0x346ed9fc, 0xad678846, 0xda60b8d0,
    0x44042d73, 0x33031de5, 0xaa0a4c5f, 0xdd0d7cc9, 0x5005713c, 0x270241aa,
    0xbe0b1010, 0xc90c2086, 0x5768b525, 0x206f85b3, 0xb966d409, 0xce61e49f,
    0x5edef90e, 0x29d9c998, 0xb0d09822, 0xc7d7a8b4, 0x59b33d17, 0x2eb40d81,
    0xb7bd5c3b, 0xc0ba6cad, 0xedb88320, 0x9abfb3b6, 0x03b6e20c, 0x74b1d29a,
    0xead54739, 0x9dd277af, 0x04db2615, 0x73dc1683, 0xe3630b12, 0x94643b84,
    0x0d6d6a3e, 0x7a6a5aa8, 0xe40ecf0b, 0x9309ff9d, 0x0a00ae27, 0x7d079eb1,
    0xf00f9344, 0x8708a3d2, 0x1e01f268, 0x6906c2fe, 0xf762575d, 0x806567cb,
    0x196c3671, 0x6e6b06e7, 0xfed41b76, 0x89d32be0, 0x10da7a5a, 0x67dd4acc,
    0xf9b9df6f, 0x8ebeeff9, 0x17b7be43, 0x60b08ed5, 0xd6d6a3e8, 0xa1d1937e,
    0x38d8c2c4, 0x4fdff252, 0xd1bb67f1, 0xa6bc5767, 0x3fb506dd, 0x48b2364b,
    0xd80d2bda, 0xaf0a1b4c, 0x36034af6, 0x41047a60, 0xdf60efc3, 0xa867df55,
    0x316e8eef, 0x4669be79, 0xcb61b38c, 0xbc66831a, 0x256fd2a0, 0x5268e236,
    0xcc0c7795, 0xbb0b4703, 0x220216b9, 0x5505262f, 0xc5ba3bbe, 0xb2bd0b28,
    0x2bb45a92, 0x5cb36a04, 0xc2d7ffa7, 0xb5d0cf31, 0x2cd99e8b, 0x5bdeae1d,
    0x9b64c2b0, 0xec63f226, 0x756aa39c, 0x026d930a, 0x9c0906a9, 0xeb0e363f,
    0x72076785, 0x05005713, 0x95bf4a82, 0xe2b87a14, 0x7bb12bae, 0x0cb61b38,
    0x92d28e9b, 0xe5d5be0d, 0x7cdcefb7, 0x0bdbdf21, 0x86d3d2d4, 0xf1d4e242,
    0x68ddb3f8, 0x1fda836e, 0x81be16cd, 0xf6b9265b, 0x6fb077e1, 0x18b74777,
    0x88085ae6, 0xff0f6a70, 0x66063bca, 0x11010b5c, 0x8f659eff, 0xf862ae69,
    0x616bffd3, 0x166ccf45, 0xa00ae278, 0xd70dd2ee, 0x4e048354, 0x3903b3c2,
    0xa7672661, 0xd06016f7, 0x4969474d, 0x3e6e77db, 0xaed16a4a, 0xd9d65adc,
    0x40df0b66, 0x37d83bf0, 0xa9bcae53, 0xdebb9ec5, 0x47b2cf7f, 0x30b5ffe9,
    0xbdbdf21c, 0xcabac28a, 0x53b39330, 0x24b4a3a6, 0xbad03605, 0xcdd70693,
    0x54de5729, 0x23d967bf, 0xb3667a2e, 0xc4614ab8, 0x5d681b02, 0x2a6f2b94,
    0xb40bbe37, 0xc30c8ea1, 0x5a05df1b, 0x2d02ef8d
};

uint32_t evt2_tcp_crc32(const uint8_t *data, uint32_t length) {
    uint32_t crc = 0xFFFFFFFF;
    for (uint32_t i = 0; i < length; i++) {
        crc = (crc >> 8) ^ crc32_table[(crc ^ data[i]) & 0xFF];
    }
    return crc ^ 0xFFFFFFFF;
}

// ============================================================================
// 辅助函数
// ============================================================================

/**
 * @brief 完整发送数据（处理部分发送）
 */
static int send_full(int sockfd, const void *buf, size_t len) {
    size_t total_sent = 0;
    const uint8_t *ptr = (const uint8_t*)buf;
    
    while (total_sent < len) {
        ssize_t sent = send(sockfd, ptr + total_sent, len - total_sent, MSG_NOSIGNAL);
        if (sent < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                // 阻塞，稍后重试
                usleep(1000);
                continue;
            }
            fprintf(stderr, "[TCP] send error: %s\n", strerror(errno));
            return -1;
        }
        if (sent == 0) {
            fprintf(stderr, "[TCP] Connection closed by peer\n");
            return -1;
        }
        total_sent += sent;
    }
    
    return total_sent;
}

/**
 * @brief 完整接收数据（处理部分接收）
 */
static int recv_full(int sockfd, void *buf, size_t len, int timeout_ms) {
    size_t total_recv = 0;
    uint8_t *ptr = (uint8_t*)buf;
    
    while (total_recv < len) {
        // 超时处理
        if (timeout_ms > 0) {
            fd_set readfds;
            struct timeval tv;
            FD_ZERO(&readfds);
            FD_SET(sockfd, &readfds);
            tv.tv_sec = timeout_ms / 1000;
            tv.tv_usec = (timeout_ms % 1000) * 1000;
            
            int ret = select(sockfd + 1, &readfds, NULL, NULL, &tv);
            if (ret < 0) {
                if (errno == EINTR) continue;
                fprintf(stderr, "[TCP] select error: %s\n", strerror(errno));
                return -1;
            }
            if (ret == 0) {
                // 超时
                return -2;
            }
        }
        
        ssize_t recvd = recv(sockfd, ptr + total_recv, len - total_recv, 0);
        if (recvd < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                usleep(1000);
                continue;
            }
            fprintf(stderr, "[TCP] recv error: %s\n", strerror(errno));
            return -1;
        }
        if (recvd == 0) {
            // 连接关闭
            return -3;
        }
        total_recv += recvd;
    }
    
    return total_recv;
}

// ============================================================================
// 发送端实现
// ============================================================================

int evt2_tcp_sender_init(EVT2TCPSender_t *sender, const char *dest_ip, uint16_t dest_port) {
    if (!sender || !dest_ip) {
        fprintf(stderr, "[TCP Sender] Invalid parameters\n");
        return -1;
    }
    
    memset(sender, 0, sizeof(EVT2TCPSender_t));
    
    // 创建套接字
    sender->sockfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sender->sockfd < 0) {
        fprintf(stderr, "[TCP Sender] Failed to create socket: %s\n", strerror(errno));
        return -1;
    }
    
    // 设置发送缓冲区大小
    int sendbuf = TCP_SEND_BUFFER_SIZE;
    if (setsockopt(sender->sockfd, SOL_SOCKET, SO_SNDBUF, &sendbuf, sizeof(sendbuf)) < 0) {
        fprintf(stderr, "[TCP Sender] Warning: Failed to set send buffer size\n");
    }
    
    // 禁用Nagle算法（降低延迟）
    int flag = 1;
    if (setsockopt(sender->sockfd, IPPROTO_TCP, TCP_NODELAY, &flag, sizeof(flag)) < 0) {
        fprintf(stderr, "[TCP Sender] Warning: Failed to disable Nagle's algorithm\n");
    }
    
    // 设置目标地址
    sender->addr.sin_family = AF_INET;
    sender->addr.sin_port = htons(dest_port);
    if (inet_pton(AF_INET, dest_ip, &sender->addr.sin_addr) <= 0) {
        fprintf(stderr, "[TCP Sender] Invalid IP address: %s\n", dest_ip);
        close(sender->sockfd);
        return -1;
    }
    
    sender->connected = 0;
    
    printf("[TCP Sender] Initialized: %s:%d\n", dest_ip, dest_port);
    return 0;
}

int evt2_tcp_sender_connect(EVT2TCPSender_t *sender) {
    if (!sender || sender->sockfd < 0) {
        fprintf(stderr, "[TCP Sender] Not initialized\n");
        return -1;
    }
    
    if (sender->connected) {
        return 0;  // 已连接
    }
    
    printf("[TCP Sender] Connecting...\n");
    
    if (connect(sender->sockfd, (struct sockaddr*)&sender->addr, sizeof(sender->addr)) < 0) {
        fprintf(stderr, "[TCP Sender] Failed to connect: %s\n", strerror(errno));
        return -1;
    }
    
    sender->connected = 1;
    printf("[TCP Sender] Connected successfully\n");
    return 0;
}

int evt2_tcp_send_packet(EVT2TCPSender_t *sender,
                         uint32_t frame_id,
                         uint32_t event_count,
                         uint64_t timestamp_us,
                         const uint8_t *evt2_data,
                         uint32_t data_size) {
    if (!sender || !evt2_data || data_size == 0) {
        return -1;
    }
    
    if (!sender->connected) {
        fprintf(stderr, "[TCP Sender] Not connected\n");
        return -1;
    }
    
    // 构造包头
    EVT2TCPPacketHeader_t header;
    header.magic = EVT2_TCP_MAGIC;
    header.frame_id = frame_id;
    header.event_count = event_count;
    header.timestamp_us = timestamp_us;
    header.payload_size = data_size;
    header.crc32 = evt2_tcp_crc32(evt2_data, data_size);
    
    // 发送包头
    if (send_full(sender->sockfd, &header, sizeof(header)) < 0) {
        sender->connected = 0;
        return -1;
    }
    
    // 发送有效载荷
    if (send_full(sender->sockfd, evt2_data, data_size) < 0) {
        sender->connected = 0;
        return -1;
    }
    
    sender->total_bytes_sent += sizeof(header) + data_size;
    sender->total_packets_sent++;
    
    return sizeof(header) + data_size;
}

void evt2_tcp_sender_close(EVT2TCPSender_t *sender) {
    if (sender && sender->sockfd >= 0) {
        close(sender->sockfd);
        sender->sockfd = -1;
        sender->connected = 0;
        printf("[TCP Sender] Closed\n");
    }
}

// ============================================================================
// 接收端实现
// ============================================================================

int evt2_tcp_receiver_init(EVT2TCPReceiver_t *receiver, uint16_t port) {
    if (!receiver) {
        fprintf(stderr, "[TCP Receiver] Invalid parameter\n");
        return -1;
    }
    
    memset(receiver, 0, sizeof(EVT2TCPReceiver_t));
    receiver->port = port;
    receiver->client_fd = -1;
    
    // 创建监听套接字
    receiver->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (receiver->listen_fd < 0) {
        fprintf(stderr, "[TCP Receiver] Failed to create socket: %s\n", strerror(errno));
        return -1;
    }
    
    // 设置SO_REUSEADDR（允许快速重启）
    int opt = 1;
    if (setsockopt(receiver->listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        fprintf(stderr, "[TCP Receiver] Warning: Failed to set SO_REUSEADDR\n");
    }
    
    // 绑定端口
    receiver->addr.sin_family = AF_INET;
    receiver->addr.sin_addr.s_addr = INADDR_ANY;
    receiver->addr.sin_port = htons(port);
    
    if (bind(receiver->listen_fd, (struct sockaddr*)&receiver->addr, sizeof(receiver->addr)) < 0) {
        fprintf(stderr, "[TCP Receiver] Failed to bind port %d: %s\n", port, strerror(errno));
        close(receiver->listen_fd);
        return -1;
    }
    
    // 开始监听
    if (listen(receiver->listen_fd, 1) < 0) {
        fprintf(stderr, "[TCP Receiver] Failed to listen: %s\n", strerror(errno));
        close(receiver->listen_fd);
        return -1;
    }
    
    printf("[TCP Receiver] Listening on port %d\n", port);
    return 0;
}

int evt2_tcp_receiver_accept(EVT2TCPReceiver_t *receiver, int timeout_sec) {
    if (!receiver || receiver->listen_fd < 0) {
        fprintf(stderr, "[TCP Receiver] Not initialized\n");
        return -1;
    }
    
    if (receiver->client_fd >= 0) {
        return 0;  // 已有连接
    }
    
    printf("[TCP Receiver] Waiting for client connection...\n");
    
    // 超时处理
    if (timeout_sec > 0) {
        fd_set readfds;
        struct timeval tv;
        FD_ZERO(&readfds);
        FD_SET(receiver->listen_fd, &readfds);
        tv.tv_sec = timeout_sec;
        tv.tv_usec = 0;
        
        int ret = select(receiver->listen_fd + 1, &readfds, NULL, NULL, &tv);
        if (ret < 0) {
            fprintf(stderr, "[TCP Receiver] select error: %s\n", strerror(errno));
            return -1;
        }
        if (ret == 0) {
            // 超时
            return -1;
        }
    }
    
    struct sockaddr_in client_addr;
    socklen_t addr_len = sizeof(client_addr);
    receiver->client_fd = accept(receiver->listen_fd, (struct sockaddr*)&client_addr, &addr_len);
    
    if (receiver->client_fd < 0) {
        fprintf(stderr, "[TCP Receiver] Failed to accept: %s\n", strerror(errno));
        return -1;
    }
    
    // 设置接收缓冲区大小
    int recvbuf = TCP_RECV_BUFFER_SIZE;
    if (setsockopt(receiver->client_fd, SOL_SOCKET, SO_RCVBUF, &recvbuf, sizeof(recvbuf)) < 0) {
        fprintf(stderr, "[TCP Receiver] Warning: Failed to set recv buffer size\n");
    }
    
    // 禁用Nagle算法
    int flag = 1;
    if (setsockopt(receiver->client_fd, IPPROTO_TCP, TCP_NODELAY, &flag, sizeof(flag)) < 0) {
        fprintf(stderr, "[TCP Receiver] Warning: Failed to disable Nagle's algorithm\n");
    }
    
    char client_ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &client_addr.sin_addr, client_ip, sizeof(client_ip));
    printf("[TCP Receiver] Client connected from %s:%d\n", client_ip, ntohs(client_addr.sin_port));
    
    return 0;
}

int evt2_tcp_receive_packet(EVT2TCPReceiver_t *receiver,
                            EVT2TCPPacketHeader_t *header,
                            uint8_t *buffer,
                            uint32_t buffer_size,
                            int timeout_ms) {
    if (!receiver || !header || !buffer) {
        return -1;
    }
    
    if (receiver->client_fd < 0) {
        fprintf(stderr, "[TCP Receiver] No client connected\n");
        return -1;
    }
    
    // 接收包头
    int ret = recv_full(receiver->client_fd, header, sizeof(EVT2TCPPacketHeader_t), timeout_ms);
    if (ret < 0) {
        if (ret == -2) {
            return -2;  // 超时
        }
        if (ret == -3) {
            close(receiver->client_fd);
            receiver->client_fd = -1;
            return -3;  // 断开连接
        }
        return -1;
    }
    
    // 验证魔数
    if (header->magic != EVT2_TCP_MAGIC) {
        fprintf(stderr, "[TCP Receiver] Invalid magic: 0x%08X\n", header->magic);
        return -1;
    }
    
    // 检查有效载荷大小
    if (header->payload_size > buffer_size) {
        fprintf(stderr, "[TCP Receiver] Payload too large: %u > %u\n", 
                header->payload_size, buffer_size);
        return -1;
    }
    
    // 接收有效载荷
    ret = recv_full(receiver->client_fd, buffer, header->payload_size, timeout_ms);
    if (ret < 0) {
        if (ret == -3) {
            close(receiver->client_fd);
            receiver->client_fd = -1;
            return -3;
        }
        return -1;
    }
    
    // 验证CRC32
    uint32_t crc = evt2_tcp_crc32(buffer, header->payload_size);
    if (crc != header->crc32) {
        fprintf(stderr, "[TCP Receiver] CRC mismatch: 0x%08X != 0x%08X\n", crc, header->crc32);
        return -1;
    }
    
    receiver->total_bytes_recv += sizeof(EVT2TCPPacketHeader_t) + header->payload_size;
    receiver->total_packets_recv++;
    
    return header->payload_size;
}

void evt2_tcp_receiver_close(EVT2TCPReceiver_t *receiver) {
    if (receiver) {
        if (receiver->client_fd >= 0) {
            close(receiver->client_fd);
            receiver->client_fd = -1;
        }
        if (receiver->listen_fd >= 0) {
            close(receiver->listen_fd);
            receiver->listen_fd = -1;
        }
        printf("[TCP Receiver] Closed\n");
    }
}

// ============================================================================
// 工具函数
// ============================================================================

int evt2_tcp_is_connected(int sockfd) {
    if (sockfd < 0) return 0;
    
    int error = 0;
    socklen_t len = sizeof(error);
    if (getsockopt(sockfd, SOL_SOCKET, SO_ERROR, &error, &len) < 0) {
        return 0;
    }
    
    if (error != 0) {
        return 0;
    }
    
    // 尝试发送0字节数据检测连接状态
    char buf[1];
    ssize_t ret = send(sockfd, buf, 0, MSG_NOSIGNAL);
    return (ret >= 0);
}


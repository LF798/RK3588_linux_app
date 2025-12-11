/**
 * @file evt2_network_raw_events.c
 * @brief 原始事件数组网络传输层实现
 */

#include "evt2_network_raw_events.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <errno.h>
#include <time.h>

// ============================================================================
// CRC32实现（复用evt2_network.c的实现）
// ============================================================================

static uint32_t crc32_table[256];
static int crc32_table_initialized = 0;

static void init_crc32_table(void) {
    if (crc32_table_initialized) return;
    
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t crc = i;
        for (int j = 0; j < 8; j++) {
            if (crc & 1) {
                crc = (crc >> 1) ^ 0xEDB88320;
            } else {
                crc = crc >> 1;
            }
        }
        crc32_table[i] = crc;
    }
    
    crc32_table_initialized = 1;
}

uint32_t raw_events_crc32(const uint8_t* data, uint32_t length) {
    if (!crc32_table_initialized) {
        init_crc32_table();
    }
    
    uint32_t crc = 0xFFFFFFFF;
    
    for (uint32_t i = 0; i < length; i++) {
        uint8_t index = (crc ^ data[i]) & 0xFF;
        crc = (crc >> 8) ^ crc32_table[index];
    }
    
    return ~crc;
}

// ============================================================================
// 发送器实现
// ============================================================================

int raw_events_sender_init(RawEventsSender_t* sender, const char* dest_ip,
                           uint16_t dest_port, int use_rtp, int enable_fragmentation) {
    if (!sender || !dest_ip) {
        fprintf(stderr, "[Raw Events Sender] Invalid parameters\n");
        return -1;
    }
    
    // 创建UDP socket
    sender->socket_fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (sender->socket_fd < 0) {
        perror("[Raw Events Sender] socket");
        return -1;
    }
    
    // 配置目标地址
    memset(&sender->dest_addr, 0, sizeof(sender->dest_addr));
    sender->dest_addr.sin_family = AF_INET;
    sender->dest_addr.sin_port = htons(dest_port);
    
    if (inet_pton(AF_INET, dest_ip, &sender->dest_addr.sin_addr) <= 0) {
        fprintf(stderr, "[Raw Events Sender] Invalid IP address: %s\n", dest_ip);
        close(sender->socket_fd);
        return -1;
    }
    
    // 设置发送缓冲区大小
    int buffer_size = RAW_EVENTS_SEND_BUFFER_SIZE;
    if (setsockopt(sender->socket_fd, SOL_SOCKET, SO_SNDBUF,
                   &buffer_size, sizeof(buffer_size)) < 0) {
        perror("[Raw Events Sender] setsockopt SO_SNDBUF");
    }
    
    // 初始化统计信息
    sender->total_packets = 0;
    sender->total_bytes = 0;
    sender->total_events = 0;
    sender->failed_packets = 0;
    
    // 初始化RTP相关字段
    sender->use_rtp = use_rtp ? 1 : 0;
    sender->rtp_sequence = 0;
    sender->rtp_ssrc = (uint32_t)time(NULL);
    sender->rtp_timestamp_base = 0;
    
    // 初始化分片控制
    sender->enable_fragmentation = enable_fragmentation ? 1 : 0;
    
    if (sender->use_rtp) {
        printf("[Raw Events Sender] Initialized with RTP: %s:%u (SSRC=0x%08X)\n",
               dest_ip, dest_port, sender->rtp_ssrc);
    } else {
        printf("[Raw Events Sender] Initialized (UDP only): %s:%u\n", dest_ip, dest_port);
    }
    
    if (sender->enable_fragmentation) {
        printf("[Raw Events Sender] Fragmentation: ENABLED\n");
    } else {
        printf("[Raw Events Sender] Fragmentation: DISABLED\n");
    }
    
    return 0;
}

int raw_events_send(
    RawEventsSender_t* sender,
    uint32_t frame_id,
    uint64_t timestamp_us,
    uint32_t width,
    uint32_t height,
    const EventCD_t* events,
    uint32_t event_count)
{
    if (!sender || !events || event_count == 0) {
        return -1;
    }
    
    if (event_count > RAW_EVENTS_MAX_EVENTS_PER_PACKET) {
        fprintf(stderr, "[Raw Events Sender] Too many events: %u > %u\n",
                event_count, RAW_EVENTS_MAX_EVENTS_PER_PACKET);
        return -1;
    }
    
    // 计算RTP时间戳（90kHz时钟）
    uint32_t rtp_timestamp = 0;
    if (sender->use_rtp) {
        if (sender->rtp_timestamp_base == 0) {
            sender->rtp_timestamp_base = (uint32_t)(timestamp_us * RTP_CLOCK_RATE / 1000000);
        }
        rtp_timestamp = (uint32_t)(timestamp_us * RTP_CLOCK_RATE / 1000000) - sender->rtp_timestamp_base;
    }
    
    // EventCD_t结构：uint16_t x (2) + uint16_t y (2) + uint8_t p (1) + uint64_t t (8) = 13字节
    // 但由于对齐，实际可能是16字节（取决于编译器）
    size_t event_size = sizeof(EventCD_t);  // 实际为16字节（64位对齐）
    uint32_t events_data_size = event_count * event_size;
    uint32_t rtp_overhead = sender->use_rtp ? RTP_HEADER_SIZE : 0;
    uint32_t header_size = sizeof(RawEventsPacketHeader_t);
    uint32_t total_packet_size = rtp_overhead + header_size + events_data_size;
    
    // 如果启用分片，检查是否需要分片
    uint32_t max_packet_size = sender->enable_fragmentation ? 8192 : 65507;  // UDP最大65507字节
    if (total_packet_size > max_packet_size && sender->enable_fragmentation) {
        fprintf(stderr, "[Raw Events Sender] Packet too large: %u bytes, needs fragmentation\n",
                total_packet_size);
        // TODO: 实现分片逻辑（如果需要）
        return -1;
    }
    
    // 分配数据包缓冲区
    uint8_t* packet_buffer = (uint8_t*)malloc(total_packet_size);
    if (!packet_buffer) {
        fprintf(stderr, "[Raw Events Sender] Failed to allocate packet buffer\n");
        return -1;
    }
    
    uint8_t* payload_ptr = packet_buffer;
    
    // 如果使用RTP，添加RTP头
    if (sender->use_rtp) {
        RTPHeader_t* rtp_header = (RTPHeader_t*)payload_ptr;
        rtp_header->version = RTP_VERSION;
        rtp_header->padding = 0;
        rtp_header->extension = 0;
        rtp_header->cc = 0;
        rtp_header->marker = 1;  // 单包，标记为帧结束
        rtp_header->pt = RTP_RAW_EVENTS_PAYLOAD_TYPE;
        rtp_header->sequence = htons(sender->rtp_sequence++);
        rtp_header->timestamp = htonl(rtp_timestamp);
        rtp_header->ssrc = htonl(sender->rtp_ssrc);
        
        payload_ptr += RTP_HEADER_SIZE;
    }
    
    // 填充原始事件包头
    RawEventsPacketHeader_t* header = (RawEventsPacketHeader_t*)payload_ptr;
    header->magic = RAW_EVENTS_PACKET_MAGIC;
    header->frame_id = frame_id;
    header->event_count = event_count;
    header->timestamp_us = timestamp_us;
    header->width = width;
    header->height = height;
    header->crc32 = 0;  // 稍后计算
    
    // 复制事件数据
    memcpy(payload_ptr + header_size, events, events_data_size);
    
    // 计算CRC32（仅包头，不含事件数据）
    header->crc32 = raw_events_crc32((uint8_t*)header, header_size);
    
    // 发送数据包
    ssize_t sent = sendto(sender->socket_fd, packet_buffer, total_packet_size, 0,
                         (struct sockaddr*)&sender->dest_addr,
                         sizeof(sender->dest_addr));
    
    free(packet_buffer);
    
    if (sent != (ssize_t)total_packet_size) {
        perror("[Raw Events Sender] sendto");
        sender->failed_packets++;
        return -1;
    }
    
    // 更新统计信息
    sender->total_packets++;
    sender->total_bytes += sent;
    sender->total_events += event_count;
    
    return 0;
}

void raw_events_sender_get_stats(const RawEventsSender_t* sender,
                                 RawEventsNetworkStats_t* stats) {
    if (!sender || !stats) return;
    
    stats->total_packets = sender->total_packets;
    stats->total_bytes = sender->total_bytes;
    stats->total_events = sender->total_events;
    stats->failed_packets = sender->failed_packets;
    stats->lost_frames = 0;
    
    if (sender->total_packets > 0) {
        stats->success_rate = 100.0 * (sender->total_packets - sender->failed_packets) /
                             sender->total_packets;
        stats->avg_events_per_packet = (double)sender->total_events / sender->total_packets;
    } else {
        stats->success_rate = 0.0;
        stats->avg_events_per_packet = 0.0;
    }
}

void raw_events_sender_close(RawEventsSender_t* sender) {
    if (!sender) return;
    
    if (sender->socket_fd >= 0) {
        close(sender->socket_fd);
        sender->socket_fd = -1;
    }
    
    printf("[Raw Events Sender] Closed. Stats: %lu packets, %lu events, %lu bytes, %lu failed\n",
           sender->total_packets, sender->total_events, sender->total_bytes, sender->failed_packets);
}

// ============================================================================
// 接收器实现
// ============================================================================

int raw_events_receiver_init(RawEventsReceiver_t* receiver,
                             uint16_t local_port, int use_rtp) {
    if (!receiver) {
        fprintf(stderr, "[Raw Events Receiver] Invalid parameters\n");
        return -1;
    }
    
    // 创建UDP socket
    receiver->socket_fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (receiver->socket_fd < 0) {
        perror("[Raw Events Receiver] socket");
        return -1;
    }
    
    // 配置本地地址
    memset(&receiver->local_addr, 0, sizeof(receiver->local_addr));
    receiver->local_addr.sin_family = AF_INET;
    receiver->local_addr.sin_addr.s_addr = INADDR_ANY;
    receiver->local_addr.sin_port = htons(local_port);
    
    // 绑定端口
    if (bind(receiver->socket_fd, (struct sockaddr*)&receiver->local_addr,
             sizeof(receiver->local_addr)) < 0) {
        perror("[Raw Events Receiver] bind");
        close(receiver->socket_fd);
        return -1;
    }
    
    // 设置接收缓冲区大小
    int buffer_size = RAW_EVENTS_RECV_BUFFER_SIZE;
    if (setsockopt(receiver->socket_fd, SOL_SOCKET, SO_RCVBUF,
                   &buffer_size, sizeof(buffer_size)) < 0) {
        perror("[Raw Events Receiver] setsockopt SO_RCVBUF");
    }
    
    // 初始化统计信息
    receiver->total_packets = 0;
    receiver->total_bytes = 0;
    receiver->total_events = 0;
    receiver->failed_packets = 0;
    receiver->last_frame_id = 0;
    receiver->lost_frames = 0;
    
    // 初始化RTP相关字段
    receiver->use_rtp = use_rtp ? 1 : 0;
    receiver->rtp_expected_sequence = 0;
    receiver->rtp_ssrc = 0;
    receiver->rtp_lost_packets = 0;
    receiver->rtp_out_of_order = 0;
    
    if (receiver->use_rtp) {
        printf("[Raw Events Receiver] Listening on port %u (RTP mode)\n", local_port);
    } else {
        printf("[Raw Events Receiver] Listening on port %u (UDP only)\n", local_port);
    }
    
    return 0;
}

int raw_events_receive(
    RawEventsReceiver_t* receiver,
    RawEventsPacketHeader_t* header,
    EventCD_t* events,
    uint32_t max_events,
    int timeout_ms)
{
    if (!receiver || !header || !events) {
        return -1;
    }
    
    // 设置超时
    if (timeout_ms > 0) {
        struct timeval tv;
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        if (setsockopt(receiver->socket_fd, SOL_SOCKET, SO_RCVTIMEO,
                      &tv, sizeof(tv)) < 0) {
            perror("[Raw Events Receiver] setsockopt SO_RCVTIMEO");
        }
    }
    
    // 接收缓冲区
    uint8_t recv_buffer[65507];  // UDP最大包大小
    
    // 接收数据
    ssize_t recv_size = recvfrom(receiver->socket_fd, recv_buffer,
                                sizeof(recv_buffer), 0, NULL, NULL);
    
    if (recv_size < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return -1;  // 超时
        }
        perror("[Raw Events Receiver] recvfrom");
        receiver->failed_packets++;
        return -1;
    }
    
    // 解析RTP头（如果启用）
    uint8_t* data_start = recv_buffer;
    uint32_t data_size = recv_size;
    
    if (receiver->use_rtp) {
        if ((size_t)recv_size < RTP_HEADER_SIZE) {
            fprintf(stderr, "[Raw Events Receiver] RTP packet too small\n");
            receiver->failed_packets++;
            return -1;
        }
        
        // 解析RTP头
        RTPHeader_t* rtp_header = (RTPHeader_t*)recv_buffer;
        
        // 验证RTP版本和负载类型
        if (rtp_header->version != RTP_VERSION) {
            fprintf(stderr, "[Raw Events Receiver] Invalid RTP version: %d\n", rtp_header->version);
            receiver->failed_packets++;
            return -1;
        }
        
        if (rtp_header->pt != RTP_RAW_EVENTS_PAYLOAD_TYPE) {
            fprintf(stderr, "[Raw Events Receiver] Invalid RTP payload type: %d\n", rtp_header->pt);
            receiver->failed_packets++;
            return -1;
        }
        
        // 提取序列号和时间戳
        uint16_t rtp_sequence = ntohs(rtp_header->sequence);
        uint32_t rtp_ssrc = ntohl(rtp_header->ssrc);
        
        // 初始化或验证SSRC
        if (receiver->rtp_ssrc == 0) {
            receiver->rtp_ssrc = rtp_ssrc;
        } else if (receiver->rtp_ssrc != rtp_ssrc) {
            fprintf(stderr, "[Raw Events Receiver] SSRC mismatch\n");
            receiver->failed_packets++;
            return -1;
        }
        
        // 检测丢包和乱序
        if (receiver->rtp_expected_sequence != 0) {
            if (rtp_sequence != receiver->rtp_expected_sequence) {
                if (rtp_sequence > receiver->rtp_expected_sequence) {
                    receiver->rtp_lost_packets += (rtp_sequence - receiver->rtp_expected_sequence);
                } else {
                    receiver->rtp_out_of_order++;
                }
            }
        }
        receiver->rtp_expected_sequence = rtp_sequence + 1;
        
        // 跳过RTP头
        data_start = recv_buffer + RTP_HEADER_SIZE;
        data_size = recv_size - RTP_HEADER_SIZE;
    }
    
    // 检查数据大小
    if (data_size < sizeof(RawEventsPacketHeader_t)) {
        fprintf(stderr, "[Raw Events Receiver] Packet too small\n");
        receiver->failed_packets++;
        return -1;
    }
    
    // 解析包头
    memcpy(header, data_start, sizeof(RawEventsPacketHeader_t));
    
    // 验证魔数
    if (header->magic != RAW_EVENTS_PACKET_MAGIC) {
        fprintf(stderr, "[Raw Events Receiver] Invalid magic: 0x%08X\n", header->magic);
        receiver->failed_packets++;
        return -1;
    }
    
    // 验证CRC32
    uint32_t received_crc = header->crc32;
    header->crc32 = 0;
    uint32_t calculated_crc = raw_events_crc32((uint8_t*)header, sizeof(RawEventsPacketHeader_t));
    
    if (received_crc != calculated_crc) {
        fprintf(stderr, "[Raw Events Receiver] CRC mismatch\n");
        receiver->failed_packets++;
        return -1;
    }
    header->crc32 = received_crc;  // 恢复CRC32
    
    // 检查事件数量
    if (header->event_count > max_events) {
        fprintf(stderr, "[Raw Events Receiver] Too many events: %u > %u\n",
                header->event_count, max_events);
        receiver->failed_packets++;
        return -1;
    }
    
    // 计算事件数据大小
    size_t event_size = sizeof(EventCD_t);
    uint32_t expected_data_size = sizeof(RawEventsPacketHeader_t) + header->event_count * event_size;
    
    if (data_size < expected_data_size) {
        fprintf(stderr, "[Raw Events Receiver] Data size mismatch: got %u, expected %u\n",
                data_size, expected_data_size);
        receiver->failed_packets++;
        return -1;
    }
    
    // 复制事件数据
    memcpy(events, data_start + sizeof(RawEventsPacketHeader_t),
           header->event_count * event_size);
    
    // 更新统计信息
    receiver->total_packets++;
    receiver->total_bytes += recv_size;
    receiver->total_events += header->event_count;
    
    // 检测丢失帧
    if (receiver->total_packets > 1) {
        uint32_t expected_frame_id = receiver->last_frame_id + 1;
        if (header->frame_id != expected_frame_id) {
            uint32_t lost = (header->frame_id > expected_frame_id) ?
                           (header->frame_id - expected_frame_id) : 0;
            receiver->lost_frames += lost;
        }
    }
    receiver->last_frame_id = header->frame_id;
    
    return header->event_count;
}

void raw_events_receiver_get_stats(const RawEventsReceiver_t* receiver,
                                   RawEventsNetworkStats_t* stats) {
    if (!receiver || !stats) return;
    
    stats->total_packets = receiver->total_packets;
    stats->total_bytes = receiver->total_bytes;
    stats->total_events = receiver->total_events;
    stats->failed_packets = receiver->failed_packets;
    stats->lost_frames = receiver->lost_frames;
    
    if (receiver->total_packets > 0) {
        stats->success_rate = 100.0 * (receiver->total_packets - receiver->failed_packets) /
                             receiver->total_packets;
        stats->avg_events_per_packet = (double)receiver->total_events / receiver->total_packets;
    } else {
        stats->success_rate = 0.0;
        stats->avg_events_per_packet = 0.0;
    }
}

void raw_events_receiver_close(RawEventsReceiver_t* receiver) {
    if (!receiver) return;
    
    if (receiver->socket_fd >= 0) {
        close(receiver->socket_fd);
        receiver->socket_fd = -1;
    }
    
    if (receiver->use_rtp) {
        printf("[Raw Events Receiver] Closed. Stats: %lu packets, %lu events, %lu bytes, %lu failed, %u lost frames\n",
               receiver->total_packets, receiver->total_events, receiver->total_bytes,
               receiver->failed_packets, receiver->lost_frames);
        printf("[RTP Stats] Lost packets: %u, Out-of-order: %u\n",
               receiver->rtp_lost_packets, receiver->rtp_out_of_order);
    } else {
        printf("[Raw Events Receiver] Closed. Stats: %lu packets, %lu events, %lu bytes, %lu failed, %u lost frames\n",
               receiver->total_packets, receiver->total_events, receiver->total_bytes,
               receiver->failed_packets, receiver->lost_frames);
    }
}


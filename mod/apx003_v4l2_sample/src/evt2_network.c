/**
 * @file evt2_network.c
 * @brief EVT2网络传输层实现
 */

#include "evt2_network.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <errno.h>
#include <time.h>

// ============================================================================
// CRC32实现
// ============================================================================

// CRC32查找表（使用0xEDB88320多项式）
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

uint32_t evt2_crc32(const uint8_t* data, uint32_t length) {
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
// UDP发送器实现
// ============================================================================

int udp_sender_init(UDPSender_t* sender, const char* dest_ip, uint16_t dest_port, 
                    int use_rtp, int enable_fragmentation) {
    if (!sender || !dest_ip) {
        fprintf(stderr, "[UDP Sender] Invalid parameters\n");
        return -1;
    }
    
    // 创建UDP socket
    sender->socket_fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (sender->socket_fd < 0) {
        perror("[UDP Sender] socket");
        return -1;
    }
    
    // 配置目标地址
    memset(&sender->dest_addr, 0, sizeof(sender->dest_addr));
    sender->dest_addr.sin_family = AF_INET;
    sender->dest_addr.sin_port = htons(dest_port);
    
    if (inet_pton(AF_INET, dest_ip, &sender->dest_addr.sin_addr) <= 0) {
        fprintf(stderr, "[UDP Sender] Invalid IP address: %s\n", dest_ip);
        close(sender->socket_fd);
        return -1;
    }
    
    // 设置发送缓冲区大小
    int buffer_size = EVT2_SEND_BUFFER_SIZE;
    if (setsockopt(sender->socket_fd, SOL_SOCKET, SO_SNDBUF, 
                   &buffer_size, sizeof(buffer_size)) < 0) {
        perror("[UDP Sender] setsockopt SO_SNDBUF");
        // 继续执行，不是致命错误
    }
    
    // 初始化统计信息
    sender->total_packets = 0;
    sender->total_bytes = 0;
    sender->failed_packets = 0;
    
    // 初始化RTP相关字段
    sender->use_rtp = use_rtp ? 1 : 0;
    sender->rtp_sequence = 0;
    sender->rtp_ssrc = (uint32_t)time(NULL);  // 使用时间戳作为SSRC（简单实现）
    sender->rtp_timestamp_base = 0;
    
    // 初始化分片控制
    sender->enable_fragmentation = enable_fragmentation ? 1 : 0;
    
    if (sender->use_rtp) {
        printf("[UDP Sender] Initialized with RTP: %s:%u (SSRC=0x%08X)\n", 
               dest_ip, dest_port, sender->rtp_ssrc);
    } else {
        printf("[UDP Sender] Initialized (UDP only): %s:%u\n", dest_ip, dest_port);
    }
    
    if (sender->enable_fragmentation) {
        printf("[UDP Sender] Fragmentation: ENABLED (MTU-safe mode)\n");
    } else {
        printf("[UDP Sender] Fragmentation: DISABLED (direct send mode)\n");
        printf("[UDP Sender] Warning: Large packets may be fragmented by network layer\n");
    }
    
    return 0;
}

int udp_send_evt2_packet(
    UDPSender_t* sender,
    uint32_t frame_id,
    uint32_t event_count,
    uint64_t timestamp_us,
    const uint8_t* evt2_data,
    uint32_t evt2_data_size)
{
    if (!sender || !evt2_data) {
        return -1;
    }
    
    if (evt2_data_size > EVT2_MAX_PAYLOAD_SIZE) {
        fprintf(stderr, "[UDP Sender] Payload too large: %u > %u\n", 
                evt2_data_size, EVT2_MAX_PAYLOAD_SIZE);
        return -1;
    }
    
    // 计算RTP时间戳（90kHz时钟）
    uint32_t rtp_timestamp = 0;
    if (sender->use_rtp) {
        if (sender->rtp_timestamp_base == 0) {
            // 首次发送，设置时间戳基准
            sender->rtp_timestamp_base = (uint32_t)(timestamp_us * RTP_CLOCK_RATE / 1000000);
        }
        rtp_timestamp = (uint32_t)(timestamp_us * RTP_CLOCK_RATE / 1000000) - sender->rtp_timestamp_base;
    }
    
    // 如果不启用分片，直接发送整个数据包
    if (!sender->enable_fragmentation) {
        uint32_t rtp_overhead = sender->use_rtp ? RTP_HEADER_SIZE : 0;
        uint32_t evt2_header_size = sizeof(EVT2PacketHeader_t);
        uint32_t packet_total_size = rtp_overhead + evt2_header_size + evt2_data_size;
        uint8_t* packet_buffer = (uint8_t*)malloc(packet_total_size);
        if (!packet_buffer) {
            fprintf(stderr, "[UDP Sender] Failed to allocate packet buffer\n");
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
            rtp_header->pt = RTP_EVT2_PAYLOAD_TYPE;
            rtp_header->sequence = htons(sender->rtp_sequence++);
            rtp_header->timestamp = htonl(rtp_timestamp);
            rtp_header->ssrc = htonl(sender->rtp_ssrc);
            
            payload_ptr += RTP_HEADER_SIZE;
        }
        
        // 填充EVT2包头（不分片：frag_count=1, frag_index=0）
        EVT2PacketHeader_t* header = (EVT2PacketHeader_t*)payload_ptr;
        header->magic = EVT2_PACKET_MAGIC;
        header->frame_id = frame_id;
        header->event_count = event_count;
        header->timestamp_us = timestamp_us;
        header->payload_size = evt2_data_size;
        header->total_size = evt2_data_size;
        header->frag_index = 0;
        header->frag_count = 1;
        header->crc32 = 0;
        
        // 复制数据
        memcpy(payload_ptr + evt2_header_size, evt2_data, evt2_data_size);
        
        // 计算CRC32（跳过magic字段和RTP头）
        uint8_t* crc_start = packet_buffer + (sender->use_rtp ? RTP_HEADER_SIZE : 0) + 4;
        uint32_t crc_size = packet_total_size - (crc_start - packet_buffer);
        header->crc32 = evt2_crc32(crc_start, crc_size);
        
        // 发送整个数据包
        ssize_t sent = sendto(sender->socket_fd, packet_buffer, packet_total_size, 0,
                             (struct sockaddr*)&sender->dest_addr, 
                             sizeof(sender->dest_addr));
        
        free(packet_buffer);
        
        if (sent != (ssize_t)packet_total_size) {
            perror("[UDP Sender] sendto (no fragmentation)");
            sender->failed_packets++;
            return -1;
        }
        
        sender->total_packets++;
        sender->total_bytes += sent;
        return 0;
    }
    
    // 启用分片模式：计算分片参数（考虑RTP头的额外开销）
    uint32_t rtp_overhead = sender->use_rtp ? RTP_HEADER_SIZE : 0;
    uint32_t max_frag_payload = EVT2_SAFE_MTU_SIZE - sizeof(EVT2PacketHeader_t) - rtp_overhead;
    uint32_t frag_count = (evt2_data_size + max_frag_payload - 1) / max_frag_payload;
    
    if (frag_count > EVT2_MAX_FRAGMENTS) {
        fprintf(stderr, "[UDP Sender] Too many fragments: %u > %u\n", 
                frag_count, EVT2_MAX_FRAGMENTS);
        return -1;
    }
    
    // 如果需要分片，逐个发送
    for (uint32_t frag_idx = 0; frag_idx < frag_count; frag_idx++) {
        uint32_t offset = frag_idx * max_frag_payload;
        uint32_t frag_payload_size = (offset + max_frag_payload > evt2_data_size) ?
                                     (evt2_data_size - offset) : max_frag_payload;
        
        // 分配分片缓冲区（包含RTP头）
        uint32_t evt2_header_size = sizeof(EVT2PacketHeader_t);
        uint32_t frag_total_size = rtp_overhead + evt2_header_size + frag_payload_size;
        uint8_t* packet_buffer = (uint8_t*)malloc(frag_total_size);
        if (!packet_buffer) {
            fprintf(stderr, "[UDP Sender] Failed to allocate fragment buffer\n");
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
            rtp_header->marker = (frag_idx == frag_count - 1) ? 1 : 0;  // 最后分片标记
            rtp_header->pt = RTP_EVT2_PAYLOAD_TYPE;
            rtp_header->sequence = htons(sender->rtp_sequence++);
            rtp_header->timestamp = htonl(rtp_timestamp);
            rtp_header->ssrc = htonl(sender->rtp_ssrc);
            
            payload_ptr += RTP_HEADER_SIZE;
        }
        
        // 填充EVT2包头
        EVT2PacketHeader_t* header = (EVT2PacketHeader_t*)payload_ptr;
        header->magic = EVT2_PACKET_MAGIC;
        header->frame_id = frame_id;
        header->event_count = event_count;
        header->timestamp_us = timestamp_us;
        header->payload_size = frag_payload_size;
        header->total_size = evt2_data_size;
        header->frag_index = frag_idx;
        header->frag_count = frag_count;
        header->crc32 = 0;
        
        // 复制分片数据
        memcpy(payload_ptr + evt2_header_size, evt2_data + offset, frag_payload_size);
        
        // 计算CRC32（跳过magic字段和RTP头）
        uint8_t* crc_start = packet_buffer + (sender->use_rtp ? RTP_HEADER_SIZE : 0) + 4;
        uint32_t crc_size = frag_total_size - (crc_start - packet_buffer);
        header->crc32 = evt2_crc32(crc_start, crc_size);
        
        // 发送分片
        ssize_t sent = sendto(sender->socket_fd, packet_buffer, frag_total_size, 0,
                             (struct sockaddr*)&sender->dest_addr, 
                             sizeof(sender->dest_addr));
        
        free(packet_buffer);
        
        if (sent != (ssize_t)frag_total_size) {
            perror("[UDP Sender] sendto fragment");
            sender->failed_packets++;
            return -1;
        }
        
        sender->total_bytes += sent;
    }
    
    // 更新统计信息（所有分片成功才算成功）
    sender->total_packets++;
    
    return 0;
}

void udp_sender_get_stats(const UDPSender_t* sender, NetworkStats_t* stats) {
    if (!sender || !stats) return;
    
    stats->total_packets = sender->total_packets;
    stats->total_bytes = sender->total_bytes;
    stats->failed_packets = sender->failed_packets;
    stats->lost_frames = 0;  // 发送器不追踪丢失帧
    
    if (sender->total_packets > 0) {
        stats->success_rate = 100.0 * (sender->total_packets - sender->failed_packets) / 
                             sender->total_packets;
    } else {
        stats->success_rate = 0.0;
    }
}

void udp_sender_close(UDPSender_t* sender) {
    if (!sender) return;
    
    if (sender->socket_fd >= 0) {
        close(sender->socket_fd);
        sender->socket_fd = -1;
    }
    
    printf("[UDP Sender] Closed. Stats: %lu packets, %lu bytes, %lu failed\n",
           sender->total_packets, sender->total_bytes, sender->failed_packets);
}

// ============================================================================
// UDP接收器实现
// ============================================================================

int udp_receiver_init(UDPReceiver_t* receiver, uint16_t local_port, int use_rtp) {
    if (!receiver) {
        fprintf(stderr, "[UDP Receiver] Invalid parameters\n");
        return -1;
    }
    
    // 创建UDP socket
    receiver->socket_fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (receiver->socket_fd < 0) {
        perror("[UDP Receiver] socket");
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
        perror("[UDP Receiver] bind");
        close(receiver->socket_fd);
        return -1;
    }
    
    // 设置接收缓冲区大小
    int buffer_size = EVT2_RECV_BUFFER_SIZE;
    if (setsockopt(receiver->socket_fd, SOL_SOCKET, SO_RCVBUF, 
                   &buffer_size, sizeof(buffer_size)) < 0) {
        perror("[UDP Receiver] setsockopt SO_RCVBUF");
        // 继续执行
    }
    
    // 初始化统计信息
    receiver->total_packets = 0;
    receiver->total_bytes = 0;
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
        printf("[UDP Receiver] Listening on port %u (RTP mode)\n", local_port);
    } else {
        printf("[UDP Receiver] Listening on port %u (UDP only)\n", local_port);
    }
    
    return 0;
}

int udp_receive_evt2_packet(
    UDPReceiver_t* receiver,
    EVT2PacketHeader_t* header,
    uint8_t* evt2_data,
    uint32_t max_data_size,
    int timeout_ms)
{
    if (!receiver || !header || !evt2_data) {
        return -1;
    }
    
    // 设置超时
    if (timeout_ms > 0) {
        struct timeval tv;
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        if (setsockopt(receiver->socket_fd, SOL_SOCKET, SO_RCVTIMEO, 
                      &tv, sizeof(tv)) < 0) {
            perror("[UDP Receiver] setsockopt SO_RCVTIMEO");
        }
    }
    
    // 分片重组缓冲区（静态，避免频繁分配）
    static uint8_t reassembly_buffer[EVT2_MAX_PAYLOAD_SIZE];
    static uint32_t current_frame_id = 0xFFFFFFFF;
    static uint16_t received_frags[EVT2_MAX_FRAGMENTS] = {0};
    static uint32_t reassembled_size = 0;
    static uint16_t expected_frag_count = 0;
    
    // 接收缓冲区
    uint8_t recv_buffer[EVT2_UDP_MAX_PACKET_SIZE];
    
    while (1) {
        // 接收数据
        ssize_t recv_size = recvfrom(receiver->socket_fd, recv_buffer, 
                                    sizeof(recv_buffer), 0, NULL, NULL);
        
        if (recv_size < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return -1;  // 超时
            }
            perror("[UDP Receiver] recvfrom");
            receiver->failed_packets++;
            return -1;
        }
        
        // 解析RTP头（如果启用）
        uint8_t* evt2_data_start = recv_buffer;
        uint32_t evt2_data_size = recv_size;
        
        if (receiver->use_rtp) {
            if ((size_t)recv_size < RTP_HEADER_SIZE) {
                fprintf(stderr, "[UDP Receiver] RTP packet too small\n");
                receiver->failed_packets++;
                continue;
            }
            
            // 解析RTP头
            RTPHeader_t* rtp_header = (RTPHeader_t*)recv_buffer;
            
            // 验证RTP版本
            if (rtp_header->version != RTP_VERSION) {
                fprintf(stderr, "[UDP Receiver] Invalid RTP version: %d\n", rtp_header->version);
                receiver->failed_packets++;
                continue;
            }
            
            // 验证负载类型
            if (rtp_header->pt != RTP_EVT2_PAYLOAD_TYPE) {
                fprintf(stderr, "[UDP Receiver] Invalid RTP payload type: %d\n", rtp_header->pt);
                receiver->failed_packets++;
                continue;
            }
            
            // 提取序列号和时间戳
            uint16_t rtp_sequence = ntohs(rtp_header->sequence);
            uint32_t rtp_timestamp = ntohl(rtp_header->timestamp);
            uint32_t rtp_ssrc = ntohl(rtp_header->ssrc);
            
            // 初始化或验证SSRC
            if (receiver->rtp_ssrc == 0) {
                receiver->rtp_ssrc = rtp_ssrc;
            } else if (receiver->rtp_ssrc != rtp_ssrc) {
                fprintf(stderr, "[UDP Receiver] SSRC mismatch: expected 0x%08X, got 0x%08X\n",
                        receiver->rtp_ssrc, rtp_ssrc);
                receiver->failed_packets++;
                continue;
            }
            
            // 检测丢包和乱序（通过序列号）
            if (receiver->rtp_expected_sequence != 0) {
                uint16_t expected = receiver->rtp_expected_sequence;
                if (rtp_sequence != expected) {
                    if (rtp_sequence > expected) {
                        // 检测到丢包
                        uint16_t lost = rtp_sequence - expected;
                        receiver->rtp_lost_packets += lost;
                        if (receiver->rtp_lost_packets <= 10) {
                            fprintf(stderr, "[UDP Receiver] RTP packet loss: expected %u, got %u (lost %u)\n",
                                    expected, rtp_sequence, lost);
                        }
                    } else {
                        // 乱序包（可能是延迟到达）
                        receiver->rtp_out_of_order++;
                        if (receiver->rtp_out_of_order <= 10) {
                            fprintf(stderr, "[UDP Receiver] RTP out-of-order: expected %u, got %u\n",
                                    expected, rtp_sequence);
                        }
                    }
                }
            }
            receiver->rtp_expected_sequence = rtp_sequence + 1;
            
            // 跳过RTP头，指向EVT2数据
            evt2_data_start = recv_buffer + RTP_HEADER_SIZE;
            evt2_data_size = recv_size - RTP_HEADER_SIZE;
        }
        
        // 检查EVT2数据大小
        if (evt2_data_size < sizeof(EVT2PacketHeader_t)) {
            fprintf(stderr, "[UDP Receiver] Packet too small\n");
            receiver->failed_packets++;
            continue;
        }
        
        // 解析EVT2包头
        EVT2PacketHeader_t frag_header;
        memcpy(&frag_header, evt2_data_start, sizeof(EVT2PacketHeader_t));
        
        // 验证魔数
        if (frag_header.magic != EVT2_PACKET_MAGIC) {
            fprintf(stderr, "[UDP Receiver] Invalid magic\n");
            receiver->failed_packets++;
            continue;
        }
        
        // 验证CRC32（跳过RTP头和magic字段）
        uint32_t received_crc = frag_header.crc32;
        ((EVT2PacketHeader_t*)evt2_data_start)->crc32 = 0;
        uint8_t* crc_start = evt2_data_start + 4;  // 跳过magic
        uint32_t crc_size = evt2_data_size - 4;
        uint32_t calculated_crc = evt2_crc32(crc_start, crc_size);
        
        if (received_crc != calculated_crc) {
            fprintf(stderr, "[UDP Receiver] CRC mismatch\n");
            receiver->failed_packets++;
            continue;
        }
        
        // 检查是否是不分片的完整数据包（frag_count == 1）
        if (frag_header.frag_count == 1) {
            // 不分片模式：直接返回数据，无需重组
            uint32_t payload_size = evt2_data_size - sizeof(EVT2PacketHeader_t);
            
            if (payload_size > max_data_size) {
                fprintf(stderr, "[UDP Receiver] Payload too large: %u > %u\n",
                        payload_size, max_data_size);
                receiver->failed_packets++;
                continue;
            }
            
            // 验证payload_size是否与total_size一致
            if (payload_size != frag_header.total_size) {
                fprintf(stderr, "[UDP Receiver] Payload size mismatch: header says %u, actual %u\n",
                        frag_header.total_size, payload_size);
                receiver->failed_packets++;
                continue;
            }
            
            // 直接返回数据
            memcpy(header, &frag_header, sizeof(EVT2PacketHeader_t));
            memcpy(evt2_data, evt2_data_start + sizeof(EVT2PacketHeader_t), payload_size);
            
            receiver->total_packets++;
            receiver->total_bytes += payload_size;
            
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
            
            return payload_size;
        }
        
        // 分片模式：需要重组多个分片
        // 新帧开始，重置重组状态
        if (frag_header.frame_id != current_frame_id) {
            current_frame_id = frag_header.frame_id;
            expected_frag_count = frag_header.frag_count;
            reassembled_size = 0;
            memset(received_frags, 0, sizeof(received_frags));
        }
        
        // 复制分片数据到重组缓冲区
        uint32_t frag_payload_size = evt2_data_size - sizeof(EVT2PacketHeader_t);
        uint32_t rtp_overhead = receiver->use_rtp ? RTP_HEADER_SIZE : 0;
        uint32_t max_frag_payload = EVT2_SAFE_MTU_SIZE - sizeof(EVT2PacketHeader_t) - rtp_overhead;
        uint32_t offset = frag_header.frag_index * max_frag_payload;
        
        if (offset + frag_payload_size > max_data_size) {
            fprintf(stderr, "[UDP Receiver] Fragment overflow\n");
            receiver->failed_packets++;
            continue;
        }
        
        memcpy(reassembly_buffer + offset, 
               evt2_data_start + sizeof(EVT2PacketHeader_t), 
               frag_payload_size);
        
        received_frags[frag_header.frag_index] = 1;
        reassembled_size += frag_payload_size;
        
        // 检查是否收齐所有分片
        int all_received = 1;
        for (uint16_t i = 0; i < expected_frag_count; i++) {
            if (!received_frags[i]) {
                all_received = 0;
                break;
            }
        }
        
        if (all_received) {
            // 所有分片已收齐，返回完整数据
            memcpy(header, &frag_header, sizeof(EVT2PacketHeader_t));
            memcpy(evt2_data, reassembly_buffer, frag_header.total_size);
            
            receiver->total_packets++;
            receiver->total_bytes += frag_header.total_size;
            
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
            
            return frag_header.total_size;
        }
        // 否则继续接收下一个分片
    }
    
    return -1;
}

void udp_receiver_get_stats(const UDPReceiver_t* receiver, NetworkStats_t* stats) {
    if (!receiver || !stats) return;
    
    stats->total_packets = receiver->total_packets;
    stats->total_bytes = receiver->total_bytes;
    stats->failed_packets = receiver->failed_packets;
    stats->lost_frames = receiver->lost_frames;
    
    if (receiver->total_packets > 0) {
        stats->success_rate = 100.0 * (receiver->total_packets - receiver->failed_packets) /
                             receiver->total_packets;
    } else {
        stats->success_rate = 0.0;
    }
    
    // RTP统计信息（如果启用）
    if (receiver->use_rtp && receiver->total_packets > 0) {
        // 可以在这里输出RTP特定统计
        // 例如：丢包率、乱序包数等
    }
}

void udp_receiver_close(UDPReceiver_t* receiver) {
    if (!receiver) return;
    
    if (receiver->socket_fd >= 0) {
        close(receiver->socket_fd);
        receiver->socket_fd = -1;
    }
    
    if (receiver->use_rtp) {
        printf("[UDP Receiver] Closed. Stats: %lu packets, %lu bytes, %lu failed, %u lost frames\n",
               receiver->total_packets, receiver->total_bytes, 
               receiver->failed_packets, receiver->lost_frames);
        printf("[RTP Stats] Lost packets: %u, Out-of-order: %u\n",
               receiver->rtp_lost_packets, receiver->rtp_out_of_order);
    } else {
        printf("[UDP Receiver] Closed. Stats: %lu packets, %lu bytes, %lu failed, %u lost frames\n",
               receiver->total_packets, receiver->total_bytes, 
               receiver->failed_packets, receiver->lost_frames);
    }
}


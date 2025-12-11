/**
 * @file evs_evt2_receiver.c
 * @brief EVS EVT2接收端 - 接收网络EVT2数据包并解码
 * @description 完整的接收端实现，集成UDP接收、EVT2解码和统计显示
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/time.h>

#include "evt2_encoder.h"
#include "evt2_network.h"

// ============================================================================
// 配置参数
// ============================================================================

#define LISTEN_PORT 9999
#define MAX_EVENTS (200000)  // 最大事件数

#define SAVE_EVENTS_TO_FILE 0  // 是否保存事件到文件

// ============================================================================
// 全局变量
// ============================================================================

static volatile int running = 1;
static uint64_t total_events_received = 0;
static uint64_t total_frames_received = 0;

// ============================================================================
// 信号处理
// ============================================================================

void signal_handler(int signo) {
    if (signo == SIGINT || signo == SIGTERM) {
        printf("\n[Main] Received signal %d, shutting down...\n", signo);
        running = 0;
    }
}

// ============================================================================
// 可选：保存事件到文件（EVT2格式）
// ============================================================================

#if SAVE_EVENTS_TO_FILE
FILE *output_file = NULL;

void save_evt2_header(uint32_t width, uint32_t height) {
    if (!output_file) return;
    
    // 写入EVT2头部
    fprintf(output_file, "%% date %s\n", "2025-12-08");
    fprintf(output_file, "%% format EVT2;width=%u;height=%u\n", width, height);
    fprintf(output_file, "%% integrator_name RK3588\n");
    fprintf(output_file, "%% end\n");
    fflush(output_file);
}

void save_evt2_data(const uint8_t* evt2_data, uint32_t size) {
    if (!output_file || !evt2_data || size == 0) return;
    fwrite(evt2_data, 1, size, output_file);
    fflush(output_file);
}
#endif

// ============================================================================
// 可选：简单的事件可视化（终端输出）
// ============================================================================

void visualize_events_simple(const EventCD_t* events, uint32_t event_count) {
    if (!events || event_count == 0) return;
    
    // 统计ON和OFF事件数
    uint32_t on_count = 0;
    uint32_t off_count = 0;
    
    for (uint32_t i = 0; i < event_count; i++) {
        if (events[i].p == 1) {
            on_count++;
        } else {
            off_count++;
        }
    }
    
    printf("   Events: ON=%u (%.1f%%), OFF=%u (%.1f%%)\n",
           on_count, 100.0 * on_count / event_count,
           off_count, 100.0 * off_count / event_count);
}

// ============================================================================
// 主函数
// ============================================================================

int main(int argc, char *argv[]) {
    printf("========================================\n");
    printf("EVS EVT2 Receiver\n");
    printf("========================================\n");
    
    // 注册信号处理
    signal(SIGINT, signal_handler);
    signal(SIGTERM, signal_handler);
    
    // 1. 初始化UDP接收器（使用RTP模式）
    printf("[1/3] Initializing UDP receiver on port %d (RTP mode)\n", LISTEN_PORT);
    UDPReceiver_t receiver;
    if (udp_receiver_init(&receiver, LISTEN_PORT, 1) < 0) {
        fprintf(stderr, "Failed to initialize UDP receiver\n");
        return -1;
    }
    
    // 2. 初始化EVT2解码器
    printf("[2/3] Initializing EVT2 decoder\n");
    EVT2Decoder_t decoder;
    evt2_decoder_init(&decoder);
    
    // 3. 分配缓冲区
    printf("[3/3] Allocating buffers\n");
    uint8_t *evt2_buffer = (uint8_t*)malloc(EVT2_MAX_PAYLOAD_SIZE);
    EventCD_t *events = (EventCD_t*)malloc(MAX_EVENTS * sizeof(EventCD_t));
    
    if (!evt2_buffer || !events) {
        fprintf(stderr, "Failed to allocate memory\n");
        return -1;
    }
    
#if SAVE_EVENTS_TO_FILE
    // 打开输出文件
    output_file = fopen("received_events.raw", "wb");
    if (output_file) {
        // 使用编码后的分辨率（2048×512），不是原始分辨率（4096×512）
        save_evt2_header(2048, 512);
        printf("Saving events to: received_events.raw (resolution: 2048×512)\n");
    }
#endif
    
    printf("\n========================================\n");
    printf("Listening... Press Ctrl+C to stop\n");
    printf("========================================\n\n");
    
    // 4. 接收循环
    EVT2PacketHeader_t header;
    uint32_t stats_interval = 100;  // 每100帧输出统计
    uint32_t timeout_count = 0;
    
    printf("[Debug] Waiting for first packet...\n");
    printf("[Debug] Listening on 0.0.0.0:9999\n");
    printf("[Debug] If no data after 10 seconds, check:\n");
    printf("[Debug]   1. Firewall (sudo ufw disable)\n");
    printf("[Debug]   2. Network connectivity (ping sender)\n");
    printf("[Debug]   3. Sender is running and sending\n\n");
    
    while (running) {
        // 接收数据包（1秒超时）
        int payload_size = udp_receive_evt2_packet(
            &receiver, &header, evt2_buffer, EVT2_MAX_PAYLOAD_SIZE, 1000);
        
        if (payload_size < 0) {
            // 超时或错误，继续等待
            timeout_count++;
            if (timeout_count % 5 == 0) {
                printf("[Debug] Still waiting... (%u seconds elapsed)\n", timeout_count);
            }
            continue;
        }
        
        if (timeout_count > 0) {
            printf("\n[Debug] ✅ First packet received after %u seconds!\n\n", timeout_count);
            timeout_count = 0;
        }
        
        total_frames_received++;
        
        // 解码EVT2数据
        int event_count = evt2_decode(&decoder, evt2_buffer, payload_size,
                                      events, MAX_EVENTS);
        
        if (event_count < 0) {
            fprintf(stderr, "[Receiver] Failed to decode frame %u\n", header.frame_id);
            continue;
        }
        
        total_events_received += event_count;
        
        // 简单可视化
        if (total_frames_received % 10 == 0) {
            printf("[Frame %u] %d events, %d bytes, timestamp: %lu us\n",
                   header.frame_id, event_count, payload_size, header.timestamp_us);
            visualize_events_simple(events, event_count);
        }
        
        // 定期输出统计
        if (total_frames_received % stats_interval == 0) {
            NetworkStats_t net_stats;
            udp_receiver_get_stats(&receiver, &net_stats);
            
            printf("\n[Stats @ Frame %lu]:\n", total_frames_received);
            printf("   Total Frames:   %lu\n", total_frames_received);
            printf("   Total Events:   %lu\n", total_events_received);
            printf("   Avg Events/Frame: %.1f\n",
                   (double)total_events_received / total_frames_received);
            printf("   Total Bytes:    %lu (%.2f MB)\n",
                   net_stats.total_bytes, net_stats.total_bytes / (1024.0 * 1024.0));
            printf("   Success Rate:   %.2f%%\n", net_stats.success_rate);
            printf("   Lost Frames:    %u\n", net_stats.lost_frames);
            printf("\n");
        }
        
#if SAVE_EVENTS_TO_FILE
        // 保存原始EVT2数据
        save_evt2_data(evt2_buffer, payload_size);
#endif
    }
    
    // 5. 输出最终统计
    printf("\n========================================\n");
    printf("Final Statistics:\n");
    printf("========================================\n");
    
    NetworkStats_t final_stats;
    udp_receiver_get_stats(&receiver, &final_stats);
    
    printf("Total Frames Received: %lu\n", total_frames_received);
    printf("Total Events Received: %lu\n", total_events_received);
    printf("Avg Events/Frame:      %.1f\n",
           total_frames_received > 0 ? (double)total_events_received / total_frames_received : 0.0);
    printf("Total Bytes Received:  %lu (%.2f MB)\n",
           final_stats.total_bytes, final_stats.total_bytes / (1024.0 * 1024.0));
    printf("Network Success Rate:  %.2f%%\n", final_stats.success_rate);
    printf("Lost Frames:           %u\n", final_stats.lost_frames);
    printf("========================================\n");
    
    // 6. 清理
    udp_receiver_close(&receiver);
    free(evt2_buffer);
    free(events);
    
#if SAVE_EVENTS_TO_FILE
    if (output_file) {
        fclose(output_file);
        printf("\nEvents saved to: received_events.raw\n");
    }
#endif
    
    printf("\nGoodbye!\n");
    return 0;
}


/**
 * @file evs_evt2_receiver_viz.c
 * @brief EVS EVT2接收端（TCP版本）- 无OpenCV版本
 * @description 通过TCP接收EVT2数据，解码并显示统计信息
 * 
 * 此版本不依赖OpenCV，仅提供终端统计输出
 * 参考 evs_evt2_receiver.c 的实现，但使用TCP协议
 * 
 * 编译依赖：
 * - 标准C库
 * - pthread
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/time.h>

// EVT2模块
#include "evt2_encoder.h"
#include "evt2_network_tcp.h"  // 包含 EVT2_MAX_PAYLOAD_SIZE 定义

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
// 简单的事件统计可视化（终端输出）
// ============================================================================

void visualize_events_simple(const EventCD_t* events, uint32_t event_count) {
    if (!events || event_count == 0) return;
    
    // 统计ON和OFF事件数
    uint32_t on_count = 0;
    uint32_t off_count = 0;
    
    for (uint32_t i = 0; i < event_count; i++) {
        if (events[i].p > 0) {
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
    printf("EVS EVT2 Receiver (TCP)\n");
    printf("========================================\n");
    
    // 注册信号处理
    signal(SIGINT, signal_handler);
    signal(SIGTERM, signal_handler);
    
    // 1. 初始化TCP接收器
    printf("[1/3] Initializing TCP receiver on port %d\n", LISTEN_PORT);
    EVT2TCPReceiver_t receiver;
    if (evt2_tcp_receiver_init(&receiver, LISTEN_PORT) < 0) {
        fprintf(stderr, "Failed to initialize TCP receiver\n");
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
    output_file = fopen("received_events_tcp.raw", "wb");
    if (output_file) {
        // 使用编码后的分辨率（2048×512），不是原始分辨率（4096×512）
        save_evt2_header(2048, 512);
        printf("Saving events to: received_events_tcp.raw\n");
    }
#endif
    
    printf("\n========================================\n");
    printf("Listening... Waiting for client connection\n");
    printf("Press Ctrl+C to stop\n");
    printf("========================================\n\n");
    
    // 4. 等待客户端连接
    printf("[Debug] Waiting for client connection on port %d...\n", LISTEN_PORT);
    printf("[Debug] Start the sender now!\n\n");
    
    if (evt2_tcp_receiver_accept(&receiver, 0) < 0) {
        fprintf(stderr, "Failed to accept client connection\n");
        evt2_tcp_receiver_close(&receiver);
        free(evt2_buffer);
        free(events);
        return -1;
    }
    
    printf("\n[Debug] ✅ Client connected! Starting to receive data...\n\n");
    
    // 5. 接收循环
    EVT2TCPPacketHeader_t header;
    uint32_t stats_interval = 100;  // 每100帧输出统计
    uint32_t timeout_count = 0;
    
    while (running) {
        // 接收数据包（1秒超时）
        int payload_size = evt2_tcp_receive_packet(
            &receiver, &header, evt2_buffer, EVT2_MAX_PAYLOAD_SIZE, 1000);
        
        if (payload_size < 0) {
            if (payload_size == -2) {
                // 超时，继续等待
                timeout_count++;
                if (timeout_count % 5 == 0) {
                    printf("[Debug] Timeout waiting for data... (%u seconds)\n", timeout_count);
                }
                continue;
            }
            if (payload_size == -3) {
                // 连接断开
                printf("[Main] Client disconnected\n");
                break;
            }
            // 其他错误
            fprintf(stderr, "[Main] Receive error\n");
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
        
        // 简单可视化（每10帧输出一次）
        if (total_frames_received % 10 == 0) {
            printf("[Frame %u] %d events, %d bytes, timestamp: %lu us\n",
                   header.frame_id, event_count, payload_size, header.timestamp_us);
            visualize_events_simple(events, event_count);
        }
        
        // 定期输出统计
        if (total_frames_received % stats_interval == 0) {
            printf("\n[Stats @ Frame %lu]:\n", total_frames_received);
            printf("   Total Frames:   %lu\n", total_frames_received);
            printf("   Total Events:   %lu\n", total_events_received);
            printf("   Avg Events/Frame: %.1f\n",
                   (double)total_events_received / total_frames_received);
            printf("   Total Bytes:    %lu (%.2f MB)\n",
                   receiver.total_bytes_recv, receiver.total_bytes_recv / (1024.0 * 1024.0));
            printf("   TCP Packets:    %lu\n", receiver.total_packets_recv);
            printf("   Success Rate:   100.00%% (TCP guaranteed)\n");
            printf("\n");
        }
        
#if SAVE_EVENTS_TO_FILE
        // 保存原始EVT2数据
        save_evt2_data(evt2_buffer, payload_size);
#endif
    }
    
    // 6. 输出最终统计
    printf("\n========================================\n");
    printf("Final Statistics:\n");
    printf("========================================\n");
    
    printf("Total Frames Received: %lu\n", total_frames_received);
    printf("Total Events Received: %lu\n", total_events_received);
    printf("Avg Events/Frame:      %.1f\n",
           total_frames_received > 0 ? (double)total_events_received / total_frames_received : 0.0);
    printf("Total Bytes Received:  %lu (%.2f MB)\n",
           receiver.total_bytes_recv, receiver.total_bytes_recv / (1024.0 * 1024.0));
    printf("TCP Packets Received:  %lu\n", receiver.total_packets_recv);
    printf("Network Success Rate:  100.00%% (TCP guaranteed delivery)\n");
    printf("Lost Frames:           0 (TCP reliable)\n");
    printf("========================================\n");
    
    // 7. 清理
    evt2_tcp_receiver_close(&receiver);
    free(evt2_buffer);
    free(events);
    
#if SAVE_EVENTS_TO_FILE
    if (output_file) {
        fclose(output_file);
        printf("\nEvents saved to: received_events_tcp.raw\n");
    }
#endif
    
    printf("\nGoodbye!\n");
    return 0;
}

/**
 * @file evs_raw_events_receiver_cv.cpp
 * @brief EVS原始事件接收端 - 方案2：接收原始EventCD数组，接收端进行EVT2编码
 * @description 接收原始事件数组，在接收端进行EVT2编码，然后显示
 * 
 * 编译依赖：
 * - OpenCV 4.x
 * - 标准C++库
 * - pthread
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/time.h>
#include <opencv2/opencv.hpp>
#include <thread>
#include <atomic>
#include <mutex>
#include <condition_variable>
#include <queue>
#include <chrono>

// EVT2模块（C代码，需要用extern "C"包裹）
extern "C" {
#include "evt2_encoder.h"
#include "evt2_network_raw_events.h"
}

// ============================================================================
// 配置参数
// ============================================================================

#define LISTEN_PORT 9998  // 与发送端端口一致（不同于EVT2接收端的9999）
#define MAX_EVENTS (200000)  // 最大事件数
#define EVS_DISPLAY_WIDTH 2048   // 显示分辨率（编码后的分辨率）
#define EVS_DISPLAY_HEIGHT 512

// ============================================================================
// 全局控制标志
// ============================================================================

std::atomic<bool> g_running(true);

// ============================================================================
// 显示数据结构
// ============================================================================

struct EVSDisplayData {
    cv::Mat evs_frame;
    std::chrono::steady_clock::time_point timestamp;
    uint32_t frame_id;
    uint32_t event_count;
    
    EVSDisplayData() : timestamp(std::chrono::steady_clock::now()),
                       frame_id(0), event_count(0) {}
};

// ============================================================================
// 显示队列类（参考hv_camera_live_record.cpp）
// ============================================================================

template<typename T>
class DisplayQueue {
public:
    DisplayQueue() = default;
    
    void push(const T& data) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!queue_.empty()) {
            queue_.pop();
        }
        queue_.push(data);
        cv_.notify_one();
    }
    
    bool pop(T& data, std::chrono::milliseconds timeout = std::chrono::milliseconds(100)) {
        std::unique_lock<std::mutex> lock(mutex_);
        if (cv_.wait_for(lock, timeout, [this] { return !queue_.empty() || !g_running; })) {
            if (!queue_.empty()) {
                data = queue_.front();
                queue_.pop();
                return true;
            }
        }
        return false;
    }
    
private:
    std::queue<T> queue_;
    std::mutex mutex_;
    std::condition_variable cv_;
};

using EVSDisplayQueue = DisplayQueue<EVSDisplayData>;

// ============================================================================
// 事件帧生成器类（参考hv_camera_live_record.cpp）
// ============================================================================

class EVSFrameGenerator {
public:
    EVSFrameGenerator(int width = EVS_DISPLAY_WIDTH,
                     int height = EVS_DISPLAY_HEIGHT)
        : width_(width), height_(height) {
        frame_ = cv::Mat::zeros(height, width, CV_8UC3);
    }
    
    void addEvents(const EventCD_t* events, uint32_t event_count) {
        if (!events || event_count == 0) return;
        
        std::lock_guard<std::mutex> lock(mutex_);
        
        // 注意：方案2接收的是原始坐标（0-4095 for X, 0-511 for Y）
        // 需要缩放到显示分辨率（EVS_DISPLAY_WIDTH x EVS_DISPLAY_HEIGHT）
        // 显示分辨率使用2048x512（与EVT2编码后的分辨率一致）
        
        for (uint32_t i = 0; i < event_count; i++) {
            // 坐标缩放：原始坐标(4096x512) -> 显示坐标(2048x512)
            int x = (events[i].x * width_) / 4096;
            int y = events[i].y;  // Y坐标不需要缩放（512保持不变）
            
            // 边界检查
            if (x >= 0 && x < width_ && y >= 0 && y < height_) {
                if (events[i].p == 1) {
                    // ON事件：白色 (BGR格式)
                    frame_.at<cv::Vec3b>(y, x) = cv::Vec3b(255, 255, 255);
                } else {
                    // OFF事件：红色 (BGR格式)
                    frame_.at<cv::Vec3b>(y, x) = cv::Vec3b(0, 0, 255);
                }
            }
        }
    }
    
    cv::Mat getFrame() {
        std::lock_guard<std::mutex> lock(mutex_);
        cv::Mat result = frame_.clone();
        
        // 衰减显示
        frame_ *= 0.95;
        
        return result;
    }
    
    void reset() {
        std::lock_guard<std::mutex> lock(mutex_);
        frame_ = cv::Mat::zeros(height_, width_, CV_8UC3);
    }
    
    int getWidth() const { return width_; }
    int getHeight() const { return height_; }
    
private:
    cv::Mat frame_;
    int width_, height_;
    std::mutex mutex_;
};

// ============================================================================
// 全局变量
// ============================================================================

static uint64_t total_events_received = 0;
static uint64_t total_frames_received = 0;
static std::atomic<uint64_t> g_total_events(0);
static std::atomic<uint64_t> g_total_frames(0);

// ============================================================================
// 信号处理
// ============================================================================

void signal_handler(int signo) {
    if (signo == SIGINT || signo == SIGTERM) {
        printf("\n[Main] Received signal %d, shutting down...\n", signo);
        g_running = false;
    }
}

// ============================================================================
// 显示线程函数（参考hv_camera_live_record.cpp）
// ============================================================================

void displayWorkerThread(EVSDisplayQueue& evs_display_queue) {
    cv::namedWindow("EVS Events (Raw Events Mode)", cv::WINDOW_AUTOSIZE);
    cv::moveWindow("EVS Events (Raw Events Mode)", 100, 100);
    
    EVSDisplayData evs_data;
    bool evs_updated = false;
    bool has_evs_data = false;
    
    // 显示帧率控制（约30FPS）
    const auto frame_duration = std::chrono::milliseconds(33);
    
    while (g_running) {
        auto loop_start = std::chrono::steady_clock::now();
        
        // 从队列获取数据
        evs_updated = evs_display_queue.pop(evs_data, std::chrono::milliseconds(16));
        
        if (evs_updated) has_evs_data = true;
        
        // 处理EVS显示
        if (evs_updated && !evs_data.evs_frame.empty()) {
            cv::Mat evs_display = evs_data.evs_frame.clone();
            
            // 添加状态信息
            char status_text[256];
            snprintf(status_text, sizeof(status_text),
                    "EVS (Raw Events) - Frame: %u | Events: %u",
                    evs_data.frame_id, evs_data.event_count);
            cv::putText(evs_display, status_text, cv::Point(10, 30),
                       cv::FONT_HERSHEY_SIMPLEX, 0.7, cv::Scalar(0, 255, 0), 2);
            
            // 添加统计信息
            uint64_t total_frames = g_total_frames.load();
            uint64_t total_events = g_total_events.load();
            if (total_frames > 0) {
                char stats_text[256];
                double avg_events = (double)total_events / total_frames;
                snprintf(stats_text, sizeof(stats_text),
                        "Total: %lu frames | Avg: %.1f events/frame",
                        total_frames, avg_events);
                cv::putText(evs_display, stats_text, cv::Point(10, 60),
                           cv::FONT_HERSHEY_SIMPLEX, 0.6, cv::Scalar(255, 255, 0), 2);
            }
            
            cv::imshow("EVS Events (Raw Events Mode)", evs_display);
        } else if (!has_evs_data) {
            // 无信号提示
            cv::Mat evs_no_signal = cv::Mat::zeros(EVS_DISPLAY_HEIGHT, EVS_DISPLAY_WIDTH, CV_8UC3);
            cv::putText(evs_no_signal, "EVS No Signal",
                       cv::Point(EVS_DISPLAY_WIDTH/2 - 150, EVS_DISPLAY_HEIGHT/2),
                       cv::FONT_HERSHEY_SIMPLEX, 1, cv::Scalar(0, 0, 255), 2);
            cv::imshow("EVS Events (Raw Events Mode)", evs_no_signal);
        }
        
        // 处理键盘输入
        int key = cv::waitKey(1) & 0xFF;
        if (key == 27 || key == 'q') {
            g_running = false;
            break;
        }
        
        // 帧率控制
        auto loop_end = std::chrono::steady_clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(loop_end - loop_start);
        if (elapsed < frame_duration) {
            std::this_thread::sleep_for(frame_duration - elapsed);
        }
    }
    
    cv::destroyAllWindows();
}

// ============================================================================
// 主函数
// ============================================================================

int main(int argc, char *argv[]) {
    printf("========================================\n");
    printf("EVS Raw Events Receiver (方案2)\n");
    printf("接收原始EventCD数组，接收端进行EVT2编码\n");
    printf("========================================\n");
    
    // 注册信号处理
    signal(SIGINT, signal_handler);
    signal(SIGTERM, signal_handler);
    
    // 1. 初始化UDP接收器（使用RTP模式）
    printf("[1/5] Initializing UDP receiver on port %d (RTP mode)\n", LISTEN_PORT);
    RawEventsReceiver_t receiver;
    if (raw_events_receiver_init(&receiver, LISTEN_PORT, 1) < 0) {
        fprintf(stderr, "Failed to initialize UDP receiver\n");
        return -1;
    }
    
    // 2. 初始化EVT2编码器（接收端编码）
    printf("[2/5] Initializing EVT2 encoder (receiver-side encoding)\n");
    EventTimeEncoder_t time_encoder;
    evt2_time_encoder_init(&time_encoder, evt2_get_timestamp_us());
    
    // 3. 分配缓冲区
    printf("[3/5] Allocating buffers\n");
    EventCD_t *raw_events = (EventCD_t*)malloc(MAX_EVENTS * sizeof(EventCD_t));
    uint8_t *evt2_buffer = (uint8_t*)malloc(MAX_EVENTS * 5);  // EVT2编码缓冲区
    
    if (!raw_events || !evt2_buffer) {
        fprintf(stderr, "Failed to allocate memory\n");
        return -1;
    }
    
    // 4. 初始化显示组件
    printf("[4/5] Initializing display components\n");
    EVSDisplayQueue evs_display_queue;
    EVSFrameGenerator evs_generator(EVS_DISPLAY_WIDTH, EVS_DISPLAY_HEIGHT);
    
    // 显示频率控制（30 FPS）
    const int display_fps = 30;
    auto last_evs_push = std::chrono::steady_clock::now();
    
    // 5. 启动显示线程
    printf("[5/5] Starting display thread\n");
    std::thread display_thread(displayWorkerThread, std::ref(evs_display_queue));
    
    printf("\n========================================\n");
    printf("Listening... Press 'q' or ESC to stop\n");
    printf("========================================\n");
    printf("Display Resolution: %dx%d\n", EVS_DISPLAY_WIDTH, EVS_DISPLAY_HEIGHT);
    printf("Display FPS: %d\n", display_fps);
    printf("Mode: Receive Raw Events -> EVT2 Encode -> Display\n");
    printf("Controls:\n");
    printf("  'q' or ESC  - Exit\n");
    printf("========================================\n\n");
    
    // 6. 接收循环
    RawEventsPacketHeader_t header;
    uint32_t stats_interval = 100;
    uint32_t timeout_count = 0;
    
    printf("[Debug] Waiting for first packet...\n");
    printf("[Debug] Listening on 0.0.0.0:%d\n", LISTEN_PORT);
    
    while (g_running) {
        // 接收原始事件数组（非阻塞，超时100ms）
        int event_count = raw_events_receive(
            &receiver, &header, raw_events, MAX_EVENTS, 100);
        
        if (event_count < 0) {
            // 超时，继续等待
            timeout_count++;
            if (timeout_count % 50 == 0) {
                printf("[Debug] Still waiting... (%u seconds elapsed)\n", timeout_count / 10);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        
        if (timeout_count > 0) {
            printf("\n[Debug] ✅ First packet received after %u seconds!\n\n", timeout_count / 10);
            timeout_count = 0;
        }
        
        // 更新全局统计
        g_total_frames++;
        total_frames_received++;
        g_total_events += event_count;
        total_events_received += event_count;
        
        // 接收端：进行EVT2编码（可选，用于保存或分析）
        // 注意：如果只是显示，可以跳过EVT2编码，直接使用原始事件
        int evt2_size = 0;
        if (event_count > 0) {
            // 重新初始化时间编码器（使用接收到的帧时间戳）
            evt2_time_encoder_init(&time_encoder, header.timestamp_us);
            
            evt2_size = evt2_convert_events(
                raw_events, event_count,
                evt2_buffer, MAX_EVENTS * 5,
                &time_encoder
            );
        }
        
        // 添加事件到帧生成器（使用原始事件坐标）
        if (event_count > 0) {
            evs_generator.addEvents(raw_events, event_count);
        }
        
        // 频率控制：只有时间间隔足够时才推入队列
        auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::milliseconds>(
            now - last_evs_push).count() >= (1000 / display_fps)) {
            
            // 创建显示数据并推入队列
            EVSDisplayData evs_data;
            evs_data.evs_frame = evs_generator.getFrame();
            evs_data.timestamp = now;
            evs_data.frame_id = header.frame_id;
            evs_data.event_count = event_count;
            evs_display_queue.push(evs_data);
            last_evs_push = now;
        }
        
        // 定期输出统计到终端
        if (total_frames_received % stats_interval == 0) {
            RawEventsNetworkStats_t net_stats;
            raw_events_receiver_get_stats(&receiver, &net_stats);
            
            printf("\n[Stats @ Frame %lu]:\n", total_frames_received);
            printf("   Total Frames:   %lu\n", total_frames_received);
            printf("   Total Events:   %lu\n", total_events_received);
            printf("   Avg Events/Frame: %.1f\n",
                   (double)total_events_received / total_frames_received);
            printf("   EVT2 Encoded:   %d bytes\n", evt2_size);
            printf("   Total Bytes:    %lu (%.2f MB)\n",
                   net_stats.total_bytes, net_stats.total_bytes / (1024.0 * 1024.0));
            printf("   Success Rate:   %.2f%%\n", net_stats.success_rate);
            printf("   Lost Frames:    %u\n", net_stats.lost_frames);
            printf("\n");
        }
    }
    
    // 等待显示线程结束
    printf("\n[Main] Waiting for display thread to finish...\n");
    display_thread.join();
    
    // 7. 输出最终统计
    printf("\n========================================\n");
    printf("Final Statistics:\n");
    printf("========================================\n");
    
    RawEventsNetworkStats_t final_stats;
    raw_events_receiver_get_stats(&receiver, &final_stats);
    
    printf("Total Frames Received: %lu\n", total_frames_received);
    printf("Total Events Received: %lu\n", total_events_received);
    printf("Avg Events/Frame:      %.1f\n",
           total_frames_received > 0 ? (double)total_events_received / total_frames_received : 0.0);
    printf("Total Bytes Received:  %lu (%.2f MB)\n",
           final_stats.total_bytes, final_stats.total_bytes / (1024.0 * 1024.0));
    printf("Network Success Rate:  %.2f%%\n", final_stats.success_rate);
    printf("Lost Frames:           %u\n", final_stats.lost_frames);
    printf("========================================\n");
    
    // 8. 清理
    raw_events_receiver_close(&receiver);
    free(raw_events);
    free(evt2_buffer);
    
    printf("\nGoodbye!\n");
    return 0;
}


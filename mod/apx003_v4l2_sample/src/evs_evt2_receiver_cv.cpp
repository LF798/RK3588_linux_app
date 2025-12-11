/**
 * @file evs_evt2_receiver_cv.cpp
 * @brief EVS EVT2接收端 - 使用OpenCV显示
 * @description 接收网络EVT2数据包，解码并使用OpenCV实时显示事件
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
#include "evt2_network.h"
}

// ============================================================================
// 配置参数
// ============================================================================

#define LISTEN_PORT 9999
#define MAX_EVENTS (200000)  // 最大事件数
// EVS显示分辨率（与EVT2编码后的分辨率一致）
// 发送端将4096×512缩放到2048×512进行编码，所以显示也使用2048×512
#define EVS_DISPLAY_WIDTH 2048   // 编码后的X坐标范围（4096缩放为2047）
#define EVS_DISPLAY_HEIGHT 512   // Y坐标未缩放

#define SAVE_EVENTS_TO_FILE 0  // 是否保存事件到文件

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
        // 容量为1，新数据直接替换旧数据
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

/**
 * @brief 将事件转换为OpenCV图像用于显示
 * 
 * 参考：hv_camera_live_record.cpp 的 EVSFrameGenerator 类
 */
class EVSFrameGenerator {
public:
    EVSFrameGenerator(int width = EVS_DISPLAY_WIDTH, 
                     int height = EVS_DISPLAY_HEIGHT) 
        : width_(width), height_(height) {
        // 初始化黑色图像（BGR格式）
        frame_ = cv::Mat::zeros(height, width, CV_8UC3);
    }
    
    /**
     * @brief 添加事件到帧
     * @param events 事件数组
     * @param event_count 事件数量
     */
    void addEvents(const EventCD_t* events, uint32_t event_count) {
        if (!events || event_count == 0) return;
        
        std::lock_guard<std::mutex> lock(mutex_);
        
        // 简单的事件可视化：正事件为白色，负事件为红色
        for (uint32_t i = 0; i < event_count; i++) {
            int x = events[i].x;
            int y = events[i].y;
            
            // 边界检查
            if (x >= 0 && x < width_ && y >= 0 && y < height_) {
                if (events[i].p == 1) {
                    // ON事件：白色 (BGR格式: B=255, G=255, R=255)
                    frame_.at<cv::Vec3b>(y, x) = cv::Vec3b(255, 255, 255);
                } else {
                    // OFF事件：红色 (BGR格式: B=0, G=0, R=255)
                    frame_.at<cv::Vec3b>(y, x) = cv::Vec3b(0, 0, 255);
                }
            }
        }
    }
    
    /**
     * @brief 获取当前帧（带衰减效果）
     * @return OpenCV Mat图像
     * 
     * 衰减效果：模拟事件相机的时间衰减特性
     */
    cv::Mat getFrame() {
        std::lock_guard<std::mutex> lock(mutex_);
        cv::Mat result = frame_.clone();
        
        // 衰减显示（让旧事件逐渐淡出）
        frame_ *= 0.95;
        
        return result;
    }
    
    /**
     * @brief 重置帧（清空所有事件）
     */
    void reset() {
        std::lock_guard<std::mutex> lock(mutex_);
        frame_ = cv::Mat::zeros(height_, width_, CV_8UC3);
    }
    
    /**
     * @brief 获取图像尺寸
     */
    int getWidth() const { return width_; }
    int getHeight() const { return height_; }
    
private:
    cv::Mat frame_;      // OpenCV 图像矩阵（BGR格式）
    int width_, height_; // 图像尺寸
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
// 可选：保存事件到文件（EVT2格式）
// ============================================================================

#if SAVE_EVENTS_TO_FILE
FILE *output_file = NULL;

void save_evt2_header(uint32_t width, uint32_t height) {
    if (!output_file) return;
    
    // 写入EVT2头部（使用编码后的分辨率）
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
// 显示线程函数（参考hv_camera_live_record.cpp）
// ============================================================================

void displayWorkerThread(EVSDisplayQueue& evs_display_queue) {
    // 创建窗口（参考hv_camera_live_record.cpp）
    cv::namedWindow("EVS Events", cv::WINDOW_AUTOSIZE);
    cv::moveWindow("EVS Events", 100, 100);
    
    EVSDisplayData evs_data;
    bool evs_updated = false;
    bool has_evs_data = false;
    
    // 显示帧率控制（约30FPS）
    const auto frame_duration = std::chrono::milliseconds(33);
    auto last_display_time = std::chrono::steady_clock::now();
    
    while (g_running) {
        auto loop_start = std::chrono::steady_clock::now();
        
        // 从队列获取数据（参考hv_camera_live_record.cpp）
        evs_updated = evs_display_queue.pop(evs_data, std::chrono::milliseconds(16));
        
        // 记录是否有数据
        if (evs_updated) has_evs_data = true;
        
        // 处理EVS显示（参考hv_camera_live_record.cpp）
        if (evs_updated && !evs_data.evs_frame.empty()) {
            cv::Mat evs_display = evs_data.evs_frame.clone();
            
            // 添加状态信息
            char status_text[256];
            snprintf(status_text, sizeof(status_text), 
                    "EVS - Frame: %u | Events: %u",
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
            
            cv::imshow("EVS Events", evs_display);
        } else if (!has_evs_data) {
            // 只有在从未收到过EVS数据时才显示无信号提示（参考hv_camera_live_record.cpp）
            cv::Mat evs_no_signal = cv::Mat::zeros(EVS_DISPLAY_HEIGHT, EVS_DISPLAY_WIDTH, CV_8UC3);
            cv::putText(evs_no_signal, "EVS No Signal", 
                       cv::Point(EVS_DISPLAY_WIDTH/2 - 150, EVS_DISPLAY_HEIGHT/2), 
                       cv::FONT_HERSHEY_SIMPLEX, 1, cv::Scalar(0, 0, 255), 2);
            cv::imshow("EVS Events", evs_no_signal);
        }
        
        // 处理键盘输入（参考hv_camera_live_record.cpp）
        int key = cv::waitKey(1) & 0xFF;
        if (key == 27 || key == 'q') { // ESC或q键退出
            g_running = false;
            break;
        }
        
        // 帧率控制：确保显示线程以稳定的30FPS运行（参考hv_camera_live_record.cpp）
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
    printf("EVS EVT2 Receiver with OpenCV Display\n");
    printf("========================================\n");
    
    // 注册信号处理
    signal(SIGINT, signal_handler);
    signal(SIGTERM, signal_handler);
    
    // 1. 初始化UDP接收器（使用RTP模式）
    printf("[1/4] Initializing UDP receiver on port %d (RTP mode)\n", LISTEN_PORT);
    UDPReceiver_t receiver;
    if (udp_receiver_init(&receiver, LISTEN_PORT, 1) < 0) {
        fprintf(stderr, "Failed to initialize UDP receiver\n");
        return -1;
    }
    
    // 2. 初始化EVT2解码器
    printf("[2/4] Initializing EVT2 decoder\n");
    EVT2Decoder_t decoder;
    evt2_decoder_init(&decoder);
    
    // 3. 分配缓冲区
    printf("[3/4] Allocating buffers\n");
    uint8_t *evt2_buffer = (uint8_t*)malloc(EVT2_MAX_PAYLOAD_SIZE);
    EventCD_t *events = (EventCD_t*)malloc(MAX_EVENTS * sizeof(EventCD_t));
    
    if (!evt2_buffer || !events) {
        fprintf(stderr, "Failed to allocate memory\n");
        return -1;
    }
    
    // 4. 初始化显示组件（参考hv_camera_live_record.cpp架构）
    printf("[4/6] Initializing display components\n");
    
    // 创建显示队列和帧生成器
    EVSDisplayQueue evs_display_queue;
    EVSFrameGenerator evs_generator(EVS_DISPLAY_WIDTH, EVS_DISPLAY_HEIGHT);
    
    // 显示频率控制（30 FPS）
    const int display_fps = 30;
    auto last_evs_push = std::chrono::steady_clock::now();
    
    // 5. 启动显示线程（参考hv_camera_live_record.cpp）
    printf("[5/6] Starting display thread\n");
    std::thread display_thread(displayWorkerThread, std::ref(evs_display_queue));
    
    printf("\n========================================\n");
    printf("Listening... Press 'q' or ESC to stop\n");
    printf("========================================\n");
    printf("Display Resolution: %dx%d\n", EVS_DISPLAY_WIDTH, EVS_DISPLAY_HEIGHT);
    printf("Display FPS: %d\n", display_fps);
    printf("Note: Resolution matches encoded resolution (2048×512)\n");
    printf("      Original device resolution: 4096×512\n");
    printf("Controls:\n");
    printf("  'q' or ESC  - Exit\n");
    printf("========================================\n\n");
    
#if SAVE_EVENTS_TO_FILE
    // 打开输出文件
    output_file = fopen("received_events.raw", "wb");
    if (output_file) {
        // 使用编码后的分辨率保存（2048×512）
        save_evt2_header(EVS_DISPLAY_WIDTH, EVS_DISPLAY_HEIGHT);
        printf("Saving events to: received_events.raw (resolution: %dx%d)\n", 
               EVS_DISPLAY_WIDTH, EVS_DISPLAY_HEIGHT);
    }
#endif
    
    // 6. 接收循环（参考hv_camera_live_record.cpp的数据处理方式）
    printf("[6/6] Starting receive loop\n");
    
    EVT2PacketHeader_t header;
    uint32_t stats_interval = 100;  // 每100帧输出统计
    uint32_t timeout_count = 0;
    
    printf("[Debug] Waiting for first packet...\n");
    printf("[Debug] Listening on 0.0.0.0:%d\n", LISTEN_PORT);
    printf("[Debug] If no data after 10 seconds, check:\n");
    printf("[Debug]   1. Firewall (sudo ufw disable)\n");
    printf("[Debug]   2. Network connectivity (ping sender)\n");
    printf("[Debug]   3. Sender is running and sending\n\n");
    
    while (g_running) {
        // 接收数据包（非阻塞，超时100ms）
        int payload_size = udp_receive_evt2_packet(
            &receiver, &header, evt2_buffer, EVT2_MAX_PAYLOAD_SIZE, 100);
        
        if (payload_size < 0) {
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
        
        // 解码EVT2数据
        int event_count = evt2_decode(&decoder, evt2_buffer, payload_size,
                                      events, MAX_EVENTS);
        
        if (event_count < 0) {
            fprintf(stderr, "[Receiver] Failed to decode frame %u\n", header.frame_id);
            continue;
        }
        
        // 更新统计
        g_total_events += event_count;
        total_events_received += event_count;
        
        // 添加事件到帧生成器（参考hv_camera_live_record.cpp的处理方式）
        if (event_count > 0) {
            evs_generator.addEvents(events, event_count);
        }
        
        // 频率控制：只有时间间隔足够时才推入队列（参考hv_camera_live_record.cpp）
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
    
    // 等待显示线程结束
    printf("\n[Main] Waiting for display thread to finish...\n");
    display_thread.join();
    
    // 7. 输出最终统计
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
    
    // 8. 清理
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


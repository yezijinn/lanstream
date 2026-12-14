#pragma once
#ifndef ETHER_STREAM_AUTOMATION_AUTOMATION_H
#define ETHER_STREAM_AUTOMATION_AUTOMATION_H

#include "calibrator.h"
#include "mcp_client.h"
#include "mcp_server.h"
#include "target_scene.h"
#include "tuner.h"

#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace automation {

// Glue between the LanStream desktop UI and one phone running com.jinn.aim.
// Everything that touches the mouse box goes through the phone's MCP tools.
class Automation {
public:
    std::function<void(McpServer&,std::vector<McpToolSpec>&)> registerJobs;
    std::function<void()> stopJobs;
    Automation() = default;
    ~Automation();
    Automation(const Automation&) = delete;
    Automation& operator=(const Automation&) = delete;

    // Phone MCP client.
    bool connectPhone(const std::string& host, int port, const std::string& token,
                      std::string* error = nullptr);
    void disconnectPhone();
    bool phoneConnected() const;
    std::string phoneHost() const;
    int phonePort() const;
    std::string phoneToken() const;
    int toolCount() const;
    std::string phoneSummary() const;

    // Local MCP server, for another AI to drive this desktop.
    bool startServer(int port, const std::string& token, std::string* error = nullptr);
    void stopServer();
    bool serverRunning() const;
    int serverPort() const;
    std::string serverToken() const;
    std::string serverUrl() const;

    // Mouse box (through the phone MCP tools).
    json::Value mouseStatus(std::string* error = nullptr);
    json::Value mouseConnect(const std::string& kind, const std::string& ip, int port,
                             const std::string& uuid, std::string* error = nullptr);
    json::Value mouseDisconnect(std::string* error = nullptr);
    json::Value mouseTestMove(std::string* error = nullptr);
    json::Value mouseRawMove(int dx, int dy, std::string* error = nullptr);
    std::wstring mouseSummary() const;

    // Target scene.
    bool openTarget(const std::wstring& imagePath, std::string* error = nullptr);
    void closeTarget();
    bool targetVisible() const;
    std::wstring targetImage() const;
    TargetScene& scene() { return scene_; }
    void setMotion(const std::string& pattern, double amplitude, double speed);

    // Pointer calibration (runs on a worker thread).
    bool startCalibration(std::string* error = nullptr);
    void stopCalibration();
    bool calibrating() const;
    json::Value calibration() const;

    // Closed loop tuning.
    bool startTuning(const std::string& pattern, int durationMs, std::string* error = nullptr);
    void stopTuning();
    void requestTuneStop() { tuner_.requestStop(); }
    bool tuning() const;
    json::Value tuningStatus() const;
    std::vector<TuneRun> tuningResults() const;

    std::wstring logs(std::size_t maxLines = 12) const;
    void log(const std::wstring& line);

private:
    void registerServerTools();
    bool busy() const;
    void calibrationLoop();

    mutable std::mutex mutex_;
    McpClient phone_;
    McpServer server_;
    TargetScene scene_;
    Tuner tuner_;
    std::string phoneToken_;
    std::wstring targetImage_;
    std::vector<McpTool> tools_;
    mutable std::mutex logMutex_;
    std::deque<std::wstring> logs_;
    mutable std::mutex mouseMutex_;
    std::wstring mouseSummary_;
    std::thread calibrationThread_;
    std::atomic<bool> calibrationRunning_{false};
    mutable std::mutex calibrationMutex_;
    CalibrationResult calibration_;
};

} // namespace automation

#endif

#pragma once
#ifndef ETHER_STREAM_AUTOMATION_MCP_SERVER_H
#define ETHER_STREAM_AUTOMATION_MCP_SERVER_H

#include "json.h"

#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace automation {

struct McpToolSpec {
    std::string name;
    std::string description;
    json::Value schema;
};

// Small HTTP/JSON-RPC MCP server so another AI can drive LanStream itself.
class McpServer {
public:
    std::function<bool(const std::string&)> blocked;
    using Handler = std::function<json::Value(const json::Value& arguments)>;

    McpServer() = default;
    ~McpServer();
    McpServer(const McpServer&) = delete;
    McpServer& operator=(const McpServer&) = delete;

    bool start(int port, const std::string& token, std::string* error = nullptr);
    void stop();
    bool running() const { return running_; }
    int port() const { return port_; }
    std::string token() const { return token_; }
    std::string url() const;

    void setTools(std::vector<McpToolSpec> tools);
    void setHandler(const std::string& name, Handler handler);

private:
    void acceptLoop();
    void handleClient(std::uintptr_t socket);
    std::string handleRequest(const std::string& request, int* status);
    std::string dispatch(const json::Value& rpc, int* status);

    std::atomic<bool> running_{false};
    int port_ = 8791;
    std::string token_;
    std::uintptr_t listener_ = ~static_cast<std::uintptr_t>(0);
    std::mutex activeMutex_;
    std::uintptr_t active_=~static_cast<std::uintptr_t>(0);
    std::thread thread_;
    mutable std::mutex mutex_;
    std::vector<McpToolSpec> tools_;
    std::map<std::string, Handler> handlers_;
};

} // namespace automation

#endif

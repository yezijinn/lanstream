#pragma once
#ifndef ETHER_STREAM_AUTOMATION_MCP_CLIENT_H
#define ETHER_STREAM_AUTOMATION_MCP_CLIENT_H

#include "json.h"

#include <mutex>
#include <memory>
#include <string>
#include <vector>

namespace automation {

struct McpTool {
    std::string name;
    std::string description;
    json::Value schema;
};

// Synchronous MCP client for the phone app. The phone answers one JSON-RPC
// object per HTTP POST (no SSE), so a request/response loop is enough.
class McpClient {
public:
    // Timestamps belong to the synchronous calling thread, never a shared last request.
    struct Timing { long long begin=0, send=0, sent=0, headers=0, peekNs=0, firstNs=0, dispatchNs=0; };
    static thread_local Timing timing;

    McpClient();
    ~McpClient();
    McpClient(const McpClient&) = delete;
    McpClient& operator=(const McpClient&) = delete;

    bool connect(const std::string& host, int port, const std::string& token,
                 std::string* error = nullptr);
    void disconnect();

    bool connected() const;
    std::string host() const;
    int port() const;
    std::string session() const;
    std::string lastError() const;

    json::Value request(const std::string& method, const json::Value& params,
                        std::string* error = nullptr);

    std::vector<McpTool> tools(std::string* error = nullptr);
    json::Value call(const std::string& name, const json::Value& arguments,
                     std::string* error = nullptr);
    // Returns the text content, parsed as JSON when possible, otherwise the raw text.
    json::Value callJson(const std::string& name, const json::Value& arguments,
                         std::string* error = nullptr);

private:
    json::Value requestLocked(const std::string& method, const json::Value& params,
                              std::string* error);
    json::Value post(const json::Value& payload, int* status, std::string* headers,
                     std::string* error);
    void setError(const std::string& error, std::string* out);

    struct Transport;
    std::unique_ptr<Transport> transport_;
    mutable std::mutex mutex_;
    bool connected_ = false;
    std::string host_;
    int port_ = 8765;
    std::string token_;
    std::string session_;
    long long nextId_ = 1;
    std::string lastError_;
};

} // namespace automation

#endif

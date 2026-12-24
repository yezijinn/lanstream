#include "mcp_server.h"
#include "../common/release_version.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <sstream>

namespace automation {
namespace {

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return text;
}

std::string trim(std::string text) {
    while (!text.empty() && (text.back() == '\r' || text.back() == '\n' ||
                             text.back() == ' ' || text.back() == '\t')) text.pop_back();
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.erase(text.begin());
    return text;
}

std::string header(const std::string& request, const std::string& name) {
    std::istringstream stream(request);
    std::string line;
    const std::string prefix = lower(name) + ":";
    std::getline(stream, line); // request line
    while (std::getline(stream, line)) {
        if (line == "\r" || line.empty()) break;
        if (line.back() == '\r') line.pop_back();
        if (lower(line).rfind(prefix, 0) == 0) return trim(line.substr(prefix.size()));
    }
    return {};
}

bool authorized(const std::string& request, const std::string& token) {
    if (token.empty()) return true;
    const std::string value = header(request, "Authorization");
    return value == "Bearer " + token;
}

void sendAll(SOCKET socket, const std::string& data) {
    std::size_t sent = 0;
    while (sent < data.size()) {
        const int n = ::send(socket, data.data() + sent,
                             static_cast<int>(data.size() - sent), 0);
        if (n <= 0) return;
        sent += static_cast<std::size_t>(n);
    }
}

std::string reason(int status) {
    switch (status) {
    case 200: return "OK";
    case 202: return "Accepted";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    default: return "Internal Server Error";
    }
}

json::Value errorReply(const json::Value& id, long long code, const std::string& message) {
    json::Value reply = json::Value::object();
    reply["jsonrpc"] = "2.0";
    reply["id"] = id;
    json::Value error = json::Value::object();
    error["code"] = code;
    error["message"] = message;
    reply["error"] = error;
    return reply;
}

} // namespace

McpServer::~McpServer() { stop(); }

std::string McpServer::url() const {
    return "http://127.0.0.1:" + std::to_string(port_) + "/mcp";
}

bool McpServer::start(int port, const std::string& token, std::string* error) {
    if (running_) return true;
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
        if (error) *error = "WSAStartup failed";
        return false;
    }
    SOCKET listener = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) {
        if (error) *error = "socket() failed";
        return false;
    }
    int reuse = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(token.empty()?INADDR_LOOPBACK:INADDR_ANY);
    address.sin_port = htons(static_cast<unsigned short>(port));
    if (::bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
        if (error) *error = "port " + std::to_string(port) + " is in use";
        closesocket(listener);
        return false;
    }
    if (::listen(listener, 8) != 0) {
        if (error) *error = "listen() failed";
        closesocket(listener);
        return false;
    }
    port_ = port;
    token_ = token;
    listener_ = static_cast<std::uintptr_t>(listener);
    running_ = true;
    thread_ = std::thread(&McpServer::acceptLoop, this);
    return true;
}

void McpServer::stop() {
    if (!running_) return;
    running_ = false;
    const SOCKET listener = static_cast<SOCKET>(listener_);
    if (listener != INVALID_SOCKET) {
        ::shutdown(listener, SD_BOTH);
        closesocket(listener);
    }
    {
        std::lock_guard<std::mutex> guard(activeMutex_);
        if(static_cast<SOCKET>(active_)!=INVALID_SOCKET) ::shutdown(static_cast<SOCKET>(active_),SD_BOTH);
    }
    if (thread_.joinable()) thread_.join();
    listener_ = ~static_cast<std::uintptr_t>(0);
    std::lock_guard<std::mutex> lock(mutex_);
    tools_.clear();
    handlers_.clear();
}

void McpServer::setTools(std::vector<McpToolSpec> tools) {
    std::lock_guard<std::mutex> lock(mutex_);
    tools_ = std::move(tools);
}

void McpServer::setHandler(const std::string& name, Handler handler) {
    std::lock_guard<std::mutex> lock(mutex_);
    handlers_[name] = std::move(handler);
}

void McpServer::acceptLoop() {
    while (running_) {
        const SOCKET listener = static_cast<SOCKET>(listener_);
        if (listener == INVALID_SOCKET) break;
        sockaddr_in peer{};
        int length = sizeof(peer);
        const SOCKET client = ::accept(listener, reinterpret_cast<sockaddr*>(&peer), &length);
        if (client == INVALID_SOCKET) {
            if (!running_) break;
            continue;
        }
        DWORD timeout = 8000;
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        {
            std::lock_guard<std::mutex> guard(activeMutex_);
            if(!running_){closesocket(client);break;}
            active_=static_cast<std::uintptr_t>(client);
        }
        handleClient(static_cast<std::uintptr_t>(client));
        {
            std::lock_guard<std::mutex> guard(activeMutex_);
            active_=~static_cast<std::uintptr_t>(0);
            closesocket(client);
        }
    }
}

void McpServer::handleClient(std::uintptr_t socketValue) {
    const SOCKET socket = static_cast<SOCKET>(socketValue);
    BOOL immediate=TRUE;
    setsockopt(socket,IPPROTO_TCP,TCP_NODELAY,reinterpret_cast<const char*>(&immediate),sizeof(immediate));
    for (unsigned count=0;running_;++count) {
        if (count) {
            // No pipelining. Keep the single accept thread available after short bursts.
            fd_set incoming; FD_ZERO(&incoming); FD_SET(socket,&incoming);
            timeval idle{0,150000};
            if (select(0,&incoming,nullptr,nullptr,&idle)<=0) break;
        }
        std::string request;
        char buffer[8192];
        std::size_t expected = 0;
        bool haveHeader = false;
        const auto deadline=GetTickCount64()+8000;
        while(running_ && GetTickCount64()<deadline) {
            fd_set reads;FD_ZERO(&reads);FD_SET(socket,&reads);
            timeval interval{0,200000};
            int ready=select(0,&reads,nullptr,nullptr,&interval);
            if(ready==SOCKET_ERROR) return;
            if(!ready) continue;
            const int read = ::recv(socket, buffer, sizeof(buffer), 0);
            if (read <= 0) break;
            request.append(buffer, static_cast<std::size_t>(read));
            if (!haveHeader) {
                const std::size_t end = request.find("\r\n\r\n");
                if (end != std::string::npos) {
                    haveHeader = true;
                    const std::string lengthText = header(request.substr(0, end + 4), "Content-Length");
                    expected = lengthText.empty() ? 0 : static_cast<std::size_t>(std::strtoull(lengthText.c_str(), nullptr, 10));
                    expected += end + 4;
                }
            }
            if (haveHeader && request.size() >= expected) break;
            if (request.size() > 8u * 1024u * 1024u) break;
        }

        if(!running_) return;
        int status = 200;
        const bool complete=running_ && haveHeader && request.size()==expected && expected<=8u*1024u*1024u;
        if(!complete) status=400;
        std::string body = complete?handleRequest(request, &status):"{}";
        std::ostringstream response;
        response << "HTTP/1.1 " << status << " " << reason(status) << "\r\n";
        response << "Content-Type: application/json; charset=utf-8\r\n";
        response << "Content-Length: " << body.size() << "\r\n";

        response << "Access-Control-Allow-Headers: Content-Type, Authorization, Mcp-Session-Id\r\n";
        response << "Cache-Control: no-store\r\n";
        const bool keep = complete && status==200 && count<255 &&
            header(request,"X-Aim-Burst")=="1" && lower(header(request,"Connection"))=="keep-alive" &&
            !header(request,"Content-Length").empty() && header(request,"Transfer-Encoding").empty();
        response << (keep ? "Connection: keep-alive\r\n\r\n" : "Connection: close\r\n\r\n");
        response << body;
        sendAll(socket, response.str());
        if (!keep) break;
    }
    ::shutdown(socket, SD_BOTH);
}

std::string McpServer::handleRequest(const std::string& request, int* status) {
    const std::size_t end = request.find("\r\n\r\n");
    if (end == std::string::npos) {
        *status = 400;
        return "{\"error\":\"bad request\"}";
    }
    const std::string head = request.substr(0, end);
    std::istringstream firstLine(head);
    std::string method, path, version;
    firstLine >> method >> path >> version;
    if (!header(head,"Origin").empty() || !authorized(head, token_)) {
        *status = 401;
        return "{\"error\":\"unauthorized\"}";
    }
    if (path == "/health") {
        return "{\"ok\":true,\"name\":\"LanStream\",\"port\":" + std::to_string(port_) + "}";
    }
    if (path != "/mcp") {
        *status = 404;
        return "{\"error\":\"not found\"}";
    }
    if (method == "GET") {
        *status = 405;
        return "{\"error\":\"use POST /mcp\"}";
    }
    if (method != "POST") {
        *status = 405;
        return "{\"error\":\"method not allowed\"}";
    }
    const std::string body = request.substr(end + 4);
    if (body.empty()) {
        *status = 400;
        return "{\"error\":\"empty body\"}";
    }
    std::string parseError;
    json::Value rpc = json::Value::parse(body, &parseError);
    if (!parseError.empty() || !rpc.isObject()) {
        *status = 200;
        return errorReply(0, -32700, "parse error").dump();
    }
    return dispatch(rpc, status);
}

std::string McpServer::dispatch(const json::Value& rpc, int* status) {
    const std::string method = rpc.at("method").asString();
    const json::Value& id = rpc.at("id");
    const bool notification = id.isNull();
    if (method == "notifications/initialized" || method == "notifications/cancelled") {
        *status = 202;
        return {};
    }
    if (notification) {
        *status = 202;
        return {};
    }
    const auto& rid = id;
    if (method == "initialize") {
        json::Value reply = json::Value::object();
        reply["jsonrpc"] = "2.0";
        reply["id"] = rid;
        json::Value result = json::Value::object();
        result["protocolVersion"] = "2025-06-18";
        json::Value caps = json::Value::object();
        json::Value tools = json::Value::object();
        tools["listChanged"] = false;
        caps["tools"] = tools;
        result["capabilities"] = caps;
        json::Value info = json::Value::object();
        info["name"] = "LanStream";
        info["version"] = LANSTREAM_VERSION;
        result["serverInfo"] = info;
        reply["result"] = result;
        return reply.dump();
    }
    if (method == "ping") {
        json::Value reply = json::Value::object();
        reply["jsonrpc"] = "2.0";
        reply["id"] = rid;
        reply["result"] = json::Value::object();
        return reply.dump();
    }
    if (method == "tools/list") {
        json::Value reply = json::Value::object();
        reply["jsonrpc"] = "2.0";
        reply["id"] = rid;
        json::Value result = json::Value::object();
        json::Value list = json::Value::array();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (const McpToolSpec& spec : tools_) {
                json::Value item = json::Value::object();
                item["name"] = spec.name;
                item["description"] = spec.description;
                item["inputSchema"] = spec.schema;
                list.push_back(std::move(item));
            }
        }
        result["tools"] = list;
        reply["result"] = result;
        return reply.dump();
    }
    if (method == "tools/call") {
        const std::string name = rpc.at("params").at("name").asString();
        const json::Value& arguments = rpc.at("params").at("arguments");
        Handler handler;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = handlers_.find(name);
            if (it != handlers_.end()) handler = it->second;
        }
        if (!handler) return errorReply(rid, -32601, "unknown tool: " + name).dump();
        json::Value reply = json::Value::object();
        reply["jsonrpc"] = "2.0";
        reply["id"] = rid;
        json::Value result = json::Value::object();
        json::Value content = json::Value::array();
        json::Value item = json::Value::object();
        item["type"] = "text";
        bool isError = false;
        try {
            if(blocked && blocked(name)) throw std::runtime_error("benchmark active");
            json::Value value = handler(arguments);
            isError = value.contains("ok") && !value.at("ok").asBool();
            item["text"] = value.isString() ? value.asString() : value.dump();
        } catch (const std::exception& e) {
            item["text"] = std::string("tool failed: ") + e.what();
            isError = true;
        }
        content.push_back(std::move(item));
        result["content"] = content;
        result["isError"] = isError;
        reply["result"] = result;
        return reply.dump();
    }
    return errorReply(rid, -32601, "unknown method: " + method).dump();
}

} // namespace automation

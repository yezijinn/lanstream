#include "mcp_client.h"
#include "../common/release_version.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winhttp.h>

#include <sstream>
#include <stdexcept>

namespace automation {
namespace {

std::wstring widen(const std::string& text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(),
                                         static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) return {};
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                        wide.data(), size);
    return wide;
}

std::string narrow(const wchar_t* text, int size) {
    if (!text || size <= 0) return {};
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, text, size, nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return {};
    std::string out(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, size, out.data(), bytes, nullptr, nullptr);
    return out;
}

struct Handle {
    HINTERNET handle = nullptr;
    ~Handle() { if (handle) WinHttpCloseHandle(handle); }
    Handle() = default;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    explicit Handle(HINTERNET h) : handle(h) {}
};

std::string headerValue(const std::string& headers, const std::string& name) {
    std::istringstream stream(headers);
    std::string line;
    const std::string prefix = name + ":";
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() < prefix.size()) continue;
        bool match = true;
        for (std::size_t i = 0; i < prefix.size(); ++i) {
            const char a = line[i];
            const char b = prefix[i];
            const char al = (a >= 'A' && a <= 'Z') ? static_cast<char>(a - 'A' + 'a') : a;
            const char bl = (b >= 'A' && b <= 'Z') ? static_cast<char>(b - 'A' + 'a') : b;
            if (al != bl) { match = false; break; }
        }
        if (!match) continue;
        std::string value = line.substr(prefix.size());
        while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.erase(value.begin());
        while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) value.pop_back();
        return value;
    }
    return {};
}

} // namespace

// Client methods serialize access. Reuse WinHTTP setup, but never share a
// request, cookies or credentials between two explicit phone connections.
struct McpClient::Transport {
    Handle session;
    Handle connection;
};
McpClient::McpClient() = default;
McpClient::~McpClient() = default;

bool McpClient::connect(const std::string& host, int port, const std::string& token,
                        std::string* error) {
    std::lock_guard<std::mutex> lock(mutex_);
    transport_.reset();
    host_ = host;
    port_ = port > 0 && port < 65536 ? port : 8765;
    token_ = token;
    session_.clear();
    connected_ = false;
    lastError_.clear();
    nextId_ = 1;

    json::Value params = json::Value::object();
    params["protocolVersion"] = "2025-06-18";
    params["capabilities"] = json::Value::object();
    json::Value info = json::Value::object();
    info["name"] = "LanStream";
    info["version"] = LANSTREAM_VERSION;
    params["clientInfo"] = info;

    std::string initError;
    json::Value result = requestLocked("initialize", params, &initError);
    if (!initError.empty()) {
        setError(initError, error);
        return false;
    }
    if (!result.isObject()) {
        setError("initialize returned no result", error);
        return false;
    }

    json::Value note = json::Value::object();
    note["jsonrpc"] = "2.0";
    note["method"] = "notifications/initialized";
    int status = 0;
    std::string headers;
    std::string postError;
    post(note, &status, &headers, &postError);
    if(!postError.empty() || status<200 || status>=300){
        setError(postError.empty()?"MCP initialization notification failed":postError,error);
        return false;
    }
    connected_ = true;
    return true;
}

void McpClient::disconnect() {
    std::lock_guard<std::mutex> lock(mutex_);
    connected_ = false;
    transport_.reset();
    host_.clear();token_.clear();
    session_.clear();
}

bool McpClient::connected() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return connected_;
}

std::string McpClient::host() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return host_;
}

int McpClient::port() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return port_;
}

std::string McpClient::session() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return session_;
}

std::string McpClient::lastError() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return lastError_;
}

json::Value McpClient::request(const std::string& method, const json::Value& params,
                               std::string* error) {
    std::lock_guard<std::mutex> lock(mutex_);
    return requestLocked(method, params, error);
}

void McpClient::setError(const std::string& message, std::string* out) {
    lastError_ = message;
    if (out) *out = message;
}

json::Value McpClient::post(const json::Value& payload, int* status, std::string* headers,
                            std::string* error) {
    if (host_.empty()) {
        if (error) *error = "MCP host is empty";
        return json::Value();
    }
    const std::string body = payload.dump();
    if (!transport_) {
        auto http=std::make_unique<Transport>();
        http->session.handle=WinHttpOpen(L"LanStream-MCP", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!http->session.handle) {
            if (error) *error="WinHttpOpen failed";
            return json::Value();
        }
        WinHttpSetTimeouts(http->session.handle, 3000, 3000, 5000, 20000);
        http->connection.handle=WinHttpConnect(http->session.handle,widen(host_).c_str(),
                                                static_cast<INTERNET_PORT>(port_),0);
        if(!http->connection.handle){
            if(error)*error="connection to "+host_+":"+std::to_string(port_)+" failed";
            return json::Value();
        }
        transport_=std::move(http);
    }
    Handle request(WinHttpOpenRequest(transport_->connection.handle, L"POST", L"/mcp", nullptr,
                                      WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0));
    if (!request.handle) {
        if (error) *error = "WinHttpOpenRequest failed";
        return json::Value();
    }

    std::wstring extra;
    extra += L"Content-Type: application/json; charset=utf-8\r\n";
    extra += L"Accept: application/json, text/event-stream\r\n";
    if (!token_.empty()) extra += L"Authorization: Bearer " + widen(token_) + L"\r\n";
    if (!session_.empty()) extra += L"Mcp-Session-Id: " + widen(session_) + L"\r\n";

    BOOL ok = WinHttpSendRequest(request.handle, extra.c_str(),
                                 static_cast<DWORD>(extra.size()), body.empty() ? nullptr : const_cast<char*>(body.data()),
                                 static_cast<DWORD>(body.size()),
                                 static_cast<DWORD>(body.size()), 0);
    if (ok) ok = WinHttpReceiveResponse(request.handle, nullptr);
    if (!ok) {
        if (error) *error = "MCP request failed (WinHTTP " + std::to_string(GetLastError()) + ")";
        return json::Value();
    }

    DWORD code = 0;
    DWORD codeSize = sizeof(code);
    WinHttpQueryHeaders(request.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &code, &codeSize, WINHTTP_NO_HEADER_INDEX);
    if (status) *status = static_cast<int>(code);
    if(code<200 || code>=300){
        if(error) *error="phone MCP HTTP "+std::to_string(code);
        return json::Value();
    }

    DWORD headerSize = 0;
    WinHttpQueryHeaders(request.handle, WINHTTP_QUERY_RAW_HEADERS_CRLF,
                        WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &headerSize, WINHTTP_NO_HEADER_INDEX);
    if (headerSize > 0) {
        std::wstring raw(headerSize / sizeof(wchar_t), L'\0');
        if (WinHttpQueryHeaders(request.handle, WINHTTP_QUERY_RAW_HEADERS_CRLF,
                                WINHTTP_HEADER_NAME_BY_INDEX, raw.data(), &headerSize,
                                WINHTTP_NO_HEADER_INDEX)) {
            const std::string text = narrow(raw.c_str(), -1);
            if (headers) *headers = text;
            const std::string sessionId = headerValue(text, "Mcp-Session-Id");
            if (!sessionId.empty()) session_ = sessionId;
        }
    }

    std::string response;
    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request.handle, &available) || available == 0) break;
        std::string chunk(available, '\0');
        DWORD read = 0;
        if (!WinHttpReadData(request.handle, chunk.data(), available, &read) || read == 0) break;
        chunk.resize(read);
        response += chunk;
    }

    if (response.empty() || code == 202) return json::Value();
    std::string parseError;
    json::Value value = json::Value::parse(response, &parseError);
    if (!parseError.empty()) {
        if (error) *error = "invalid MCP response: " + parseError;
        return json::Value();
    }
    return value;
}

json::Value McpClient::requestLocked(const std::string& method, const json::Value& params,
                                     std::string* error) {
    if(error) error->clear();
    if(!connected_ && method!="initialize"){
        setError("phone MCP is disconnected",error);return json::Value();
    }
    json::Value payload = json::Value::object();
    payload["jsonrpc"] = "2.0";
    payload["id"] = nextId_++;
    payload["method"] = method;
    if (!params.isNull()) payload["params"] = params;

    int status = 0;
    std::string headers;
    std::string postError;
    json::Value reply = post(payload, &status, &headers, &postError);
    if (!postError.empty()) {
        setError(postError, error);
        return json::Value();
    }
    if (reply.isNull() || reply.at("id").asInt(-1)!=payload.at("id").asInt()) {
        setError("empty or mismatched MCP reply",error);
        return json::Value();
    }
    if (reply.contains("error")) {
        const json::Value& err = reply.at("error");
        std::string message = err.at("message").asString("MCP error");
        const long long code = err.at("code").asInt(0);
        if (code) message = std::to_string(code) + ": " + message;
        setError(message, error);
        return json::Value();
    }
    if (!reply.contains("result")) {
        setError("MCP reply has no result", error);
        return json::Value();
    }
    return reply.at("result");
}

std::vector<McpTool> McpClient::tools(std::string* error) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<McpTool> out;
    json::Value result = requestLocked("tools/list", json::Value::object(), error);
    if (!result.isObject()) return out;
    const json::Value& list = result.at("tools");
    for (std::size_t i = 0; i < list.size(); ++i) {
        const json::Value& item = list[i];
        McpTool tool;
        tool.name = item.at("name").asString();
        tool.description = item.at("description").asString();
        tool.schema = item.at("inputSchema");
        if (!tool.name.empty()) out.push_back(std::move(tool));
    }
    return out;
}

json::Value McpClient::call(const std::string& name, const json::Value& arguments,
                            std::string* error) {
    std::lock_guard<std::mutex> lock(mutex_);
    json::Value params = json::Value::object();
    params["name"] = name;
    params["arguments"] = arguments.isObject() ? arguments : json::Value::object();
    return requestLocked("tools/call", params, error);
}

json::Value McpClient::callJson(const std::string& name, const json::Value& arguments,
                                std::string* error) {
    json::Value result = call(name, arguments, error);
    if (error && !error->empty()) return json::Value();
    if (result.at("isError").asBool(false)) {
        std::string text;
        const json::Value& content = result.at("content");
        for (std::size_t i = 0; i < content.size(); ++i) {
            if (content[i].at("type").asString() == "text")
                text += content[i].at("text").asString();
        }
        if (text.empty()) text = name + " failed";
        if (error) *error = text;
        return json::Value();
    }
    std::string text;
    const json::Value& content = result.at("content");
    for (std::size_t i = 0; i < content.size(); ++i) {
        if (content[i].at("type").asString() == "text")
            text += content[i].at("text").asString();
    }
    if (text.empty()) return json::Value();
    std::string parseError;
    json::Value parsed = json::Value::parse(text, &parseError);
    return parseError.empty() ? parsed : json::Value(text);
}

} // namespace automation

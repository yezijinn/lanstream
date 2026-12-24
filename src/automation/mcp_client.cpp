#include "mcp_client.h"
#include "../common/release_version.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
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
static long long ticks();
struct McpClient::Transport {
    // Only for the paired phone's small, fixed-length local MCP exchanges.
    // Never retry a request once any part could have reached the phone.
    SOCKET direct=INVALID_SOCKET;
    ULONGLONG last=0;
    bool initialized=false;
    void resetSocket(){
        if(direct!=INVALID_SOCKET)closesocket(direct);
        direct=INVALID_SOCKET;
    }
    ~Transport(){resetSocket();if(initialized)WSACleanup();}
    bool prepare(const std::string& host,int port){
        if(direct!=INVALID_SOCKET && GetTickCount64()-last<1200)return true;
        resetSocket();
        sockaddr_in addr{};
        if(InetPtonA(AF_INET,host.c_str(),&addr.sin_addr)!=1)return false;
        auto ip=ntohl(addr.sin_addr.s_addr);
        if((ip>>24)!=10 && (ip>>20)!=0xac1 && (ip>>16)!=0xc0a8)return false;
        if(!initialized){
            WSADATA d{};
            if(WSAStartup(MAKEWORD(2,2),&d))return false;
            initialized=true;
        }
        addr.sin_family=AF_INET;
        addr.sin_port=htons(static_cast<u_short>(port));
        SOCKET s=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
        if(s==INVALID_SOCKET)return false;
        DWORD one=1,timeout=1500;
        u_long nb=1;
        auto fail=[&](){closesocket(s);return false;};
        if(ioctlsocket(s,FIONBIO,&nb))return fail();
        if(::connect(s,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))){
            if(WSAGetLastError()!=WSAEWOULDBLOCK)return fail();
            WSAPOLLFD poll{s,POLLWRNORM,0};
            if(WSAPoll(&poll,1,250)!=1 || !(poll.revents&POLLWRNORM) ||
                (poll.revents&(POLLERR|POLLHUP|POLLNVAL)))return fail();
        }
        nb=0;
        if(ioctlsocket(s,FIONBIO,&nb) ||
           setsockopt(s,IPPROTO_TCP,TCP_NODELAY,reinterpret_cast<char*>(&one),sizeof(one)) ||
           setsockopt(s,SOL_SOCKET,SO_RCVTIMEO,reinterpret_cast<char*>(&timeout),sizeof(timeout)) ||
           setsockopt(s,SOL_SOCKET,SO_SNDTIMEO,reinterpret_cast<char*>(&timeout),sizeof(timeout)))return fail();
        direct=s;
        return true;
    }
    json::Value exchange(const std::string& request,int* status,std::string* headers,std::string* error){
        auto fail=[&](){
            resetSocket();
            if(error)*error="Phone MCP delivery uncertain. Check mouse status before continuing.";
            return json::Value();
        };
        timing.send=ticks();
        auto deadline=GetTickCount64()+1500;
        for(size_t off=0;off<request.size();){
            int n=::send(direct,request.data()+off,static_cast<int>(request.size()-off),0);
            if(n<=0)return fail();
            off+=n;
        }
        timing.sent=ticks();
        std::string reply;
        size_t end=std::string::npos;
        char buf[4096];
        for(;;){
            if(GetTickCount64()>=deadline)return fail();
            int n=recv(direct,buf,sizeof(buf),0);
            if(n<=0)return fail();
            reply.append(buf,n);
            if(end==std::string::npos){
                auto pos=reply.find("\r\n\r\n");
                if(pos==std::string::npos){if(reply.size()>8192)return fail();continue;}
                timing.headers=ticks();
                *headers=reply.substr(0,pos+4);
                auto len=headerValue(*headers,"Content-Length");
                if(reply.compare(0,13,"HTTP/1.1 200 ")!=0 || len.empty() || len.size()>6 ||
                   len.find_first_not_of("0123456789")!=std::string::npos ||
                   !headerValue(*headers,"Transfer-Encoding").empty())return fail();
                end=pos+4+std::stoul(len);
            }
            if(reply.size()>=end)break;
        }
        if(reply.size()!=end)return fail();
        std::string why;
        auto result=json::Value::parse(reply.substr(headers->size()),&why);
        if(!why.empty() || !result.isObject())return fail();
        *status=200;
        last=GetTickCount64();
        if(headerValue(*headers,"Connection")!="keep-alive")resetSocket();
        return result;
    }

    Handle session;
    Handle connection;
};
thread_local McpClient::Timing McpClient::timing{};
static long long ticks() {
    LARGE_INTEGER value{};
    QueryPerformanceCounter(&value);
    return value.QuadPart;
}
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
    timing={}; timing.begin=ticks();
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
    const auto op=payload.at("params").at("name").asString();
    if (connected_ && !session_.empty() && payload.at("method").asString()=="tools/call" &&
        (op=="mouse_status" || op=="mouse_raw_move") && body.size()<=4096 &&
        session_.size()<256 && token_.size()<2048 &&
        session_.find_first_of("\r\n")==std::string::npos && token_.find_first_of("\r\n")==std::string::npos &&
        transport_->prepare(host_,port_)) {
        std::string req="POST /mcp HTTP/1.1\r\nHost: "+host_+":"+std::to_string(port_)+
            "\r\nConnection: keep-alive\r\nX-Aim-Burst: 1\r\nX-Aim-Desktop: 1\r\nContent-Type: application/json\r\n";
        if(!token_.empty())req+="Authorization: Bearer "+token_+"\r\n";
        req+="Mcp-Session-Id: "+session_+"\r\nContent-Length: "+std::to_string(body.size())+"\r\n\r\n"+body;
        return transport_->exchange(req,status,headers,error);
    }
    Handle request(WinHttpOpenRequest(transport_->connection.handle, L"POST", L"/mcp", nullptr,
                                      WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0));
    if (!request.handle) {
        if (error) *error = "WinHttpOpenRequest failed";
        return json::Value();
    }

    // Opt into the phone's bounded persistent connection. connect() already
    // initializes the session before the first tool call.
    std::wstring extra = L"X-Aim-Burst: 1\r\nX-Aim-Desktop: 1\r\n";
    extra += L"Content-Type: application/json; charset=utf-8\r\n";
    extra += L"Accept: application/json, text/event-stream\r\n";
    if (!token_.empty()) extra += L"Authorization: Bearer " + widen(token_) + L"\r\n";
    if (!session_.empty()) extra += L"Mcp-Session-Id: " + widen(session_) + L"\r\n";

    DWORD disabled = WINHTTP_DISABLE_REDIRECTS;
    if (!WinHttpSetOption(request.handle, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled))) {
        if (error) *error="Cannot disable MCP redirects";
        return json::Value();
    }
    timing.send=ticks();
    BOOL ok = WinHttpSendRequest(request.handle, extra.c_str(),
                                 static_cast<DWORD>(extra.size()), body.empty() ? nullptr : const_cast<char*>(body.data()),
                                 static_cast<DWORD>(body.size()),
                                 static_cast<DWORD>(body.size()), 0);
    timing.sent=ticks();
    if (ok) ok = WinHttpReceiveResponse(request.handle, nullptr);
    timing.headers=ticks();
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
            const std::string text = narrow(raw.data(), static_cast<int>(headerSize / sizeof(wchar_t)));
            if (headers) *headers = text;
            const std::string sessionId = headerValue(text, "Mcp-Session-Id");
            if (payload.at("method").asString()=="initialize" && !sessionId.empty() && sessionId.find_first_of("\r\n")==std::string::npos) session_ = sessionId;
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
    if (reply.isObject()) {
        timing.peekNs=reply.at("peekNs").asInt();
        timing.firstNs=reply.at("firstNs").asInt();
        timing.dispatchNs=reply.at("dispatchNs").asInt();
    }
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

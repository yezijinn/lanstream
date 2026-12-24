#include "target_motion.h"
#include "automation.h"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace automation {
namespace {

std::wstring wide(const std::string& text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(),
                                         static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                        out.data(), size);
    return out;
}

std::string narrow(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(),
                                         static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                        out.data(), size, nullptr, nullptr);
    return out;
}

json::Value errorObject(const std::string& message) {
    json::Value value = json::Value::object();
    value["ok"] = false;
    value["error"] = message;
    return value;
}

json::Value schema() {
    json::Value value = json::Value::object();
    value["type"] = "object";
    value["properties"] = json::Value::object();
    return value;
}

void property(json::Value& schemaValue, const std::string& name, const std::string& type,
              const std::string& description) {
    json::Value item = json::Value::object();
    item["type"] = type;
    item["description"] = description;
    schemaValue["properties"][name] = std::move(item);
}

McpToolSpec tool(const std::string& name, const std::string& description,
                 const json::Value& input) {
    McpToolSpec spec;
    spec.name = name;
    spec.description = description;
    spec.schema = input;
    return spec;
}

} // namespace

Automation::~Automation() {
    stopServer();
    stopTuning();
    stopCalibration();
    scene_.close();
}

bool Automation::connectPhone(const std::string& host, int port, const std::string& token,
                              std::string* error) {
    if(busy()){if(error) *error="请等待当前联调结束";return false;}
    if (host.find_first_not_of(" \t\r\n") == std::string::npos || port < 1 || port > 65535) {
        if (error) *error = "请填写手机的本机 IPv4 和 MCP 网关端口（1–65535）";
        return false;
    }
    std::string local;
    if (!phone_.connect(host, port, token, &local)) {
        log(L"[phone] connect failed: " + wide(local));
        if (error) *error = local;
        return false;
    }
    std::string toolsError;
    auto available=phone_.tools(&toolsError);
    if(!toolsError.empty() || available.empty()){
        phone_.disconnect();
        if(error)*error=toolsError.empty()?"empty phone tool list":toolsError;
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    phoneToken_ = token;
    tools_ = std::move(available);
    log(L"[phone] connected " + wide(host) + L":" + std::to_wstring(port) + L", tools " +
        std::to_wstring(tools_.size()));
    return true;
}

void Automation::disconnectPhone() {
    stopTuning();stopCalibration();
    phone_.disconnect();
    std::lock_guard<std::mutex> lock(mutex_);
    phoneToken_.clear();tools_.clear();
    log(L"[手机] 已断开");
}

bool Automation::phoneConnected() const { return phone_.connected(); }
std::string Automation::phoneHost() const { return phone_.host(); }
int Automation::phonePort() const { return phone_.port(); }
std::string Automation::phoneToken() const { std::lock_guard<std::mutex> lock(mutex_);return phoneToken_; }

int Automation::toolCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<int>(tools_.size());
}

std::string Automation::phoneSummary() const {
    if (!phone_.connected()) return "not connected";
    std::lock_guard<std::mutex> lock(mutex_);
    return phone_.host() + ":" + std::to_string(phone_.port()) + " / " +
           std::to_string(tools_.size()) + " tools";
}

bool Automation::startServer(int port, const std::string& token, std::string* error) {
    if (serverRunning()) {
        if (serverPort() == port && serverToken()==token) return true;
        stopServer();
    }
    // The accept thread may serve a tools/call immediately after listen.
    registerServerTools();
    if (!server_.start(port, token, error)) {
        log(L"[MCP] server start failed: " + wide(error ? *error : std::string("unknown")));
        return false;
    }
    log(L"[MCP] server started at " + wide(serverUrl()));
    return true;
}

void Automation::stopServer() {
    server_.stop();
    if(stopJobs) stopJobs();
    log(L"[MCP] server stopped");
}

bool Automation::serverRunning() const { return server_.running(); }
int Automation::serverPort() const { return server_.port(); }
std::string Automation::serverToken() const { return server_.token(); }
std::string Automation::serverUrl() const { return server_.url(); }

json::Value Automation::mouseStatus(std::string* error) {
    json::Value result = phone_.callJson("mouse_status", json::Value::object(), error);
    if (error && !error->empty()) {
        log(L"[box] mouse_status failed: " + wide(*error));
        return errorObject(*error);
    }
    std::lock_guard<std::mutex> lock(mouseMutex_);
    mouseSummary_ = L"\u76d2\u5b50: ";
    mouseSummary_ += result.at("connected").asBool() ? L"\u5df2\u8fde\u63a5" : L"\u672a\u8fde\u63a5";
    mouseSummary_ += result.at("output").asBool() ? L" / \u8f93\u51fa\u5f00" : L" / \u8f93\u51fa\u5173";
    if(result.at("buttons").isNumber()) mouseSummary_+=L" / 按键 "+std::to_wstring(result.at("buttons").asInt());
    if(result.at("kind").asString()=="makcu"){
        const auto& edges=result.at("buttonEvents").asArray();
        std::wstring history=L"MAKCU 最近按键掩码";
        for(size_t i=edges.size()>10?edges.size()-10:0;i<edges.size();++i)
            history+=L" "+std::to_wstring(edges[i].at("mask").asInt());
        if(!edges.empty()) log(history);
    }
    mouseSummary_ += L" / USB " + std::to_wstring(result.at("devices").size());
    const std::string status = result.at("status").asString("");
    if (!status.empty()) mouseSummary_ += L" / " + wide(status);
    return result;
}

json::Value Automation::mouseConnect(const std::string& kind, const std::string& ip, int port,
                                     const std::string& uuid, std::string* error) {
    json::Value args = json::Value::object();
    args["kind"] = kind;
    if(kind=="kmbox" && (!ip.empty() || !uuid.empty()) &&
        (ip.empty() || uuid.empty() || port<1 || port>65535)){
        if(error)*error="KMBoxNet 需要完整的 IP、端口与 UUID，或全部使用手机设置";
        return errorObject("Incomplete KMBoxNet parameters");
    }
    if (kind == "kmbox" && !ip.empty()) {
        args["ip"] = ip;
        args["port"] = port;
        args["uuid"] = uuid;
    }
    json::Value result = phone_.callJson("mouse_connect", args, error);
    if (error && !error->empty()) {
        log(L"[box] mouse_connect failed: " + wide(*error));
        return errorObject(*error);
    }
    log(L"[box] mouse_connect " + wide(kind) + L" requested");
    std::string statusError;
    mouseStatus(&statusError);
    return result;
}

json::Value Automation::mouseDisconnect(std::string* error) {
    json::Value result = phone_.callJson("mouse_disconnect", json::Value::object(), error);
    if (error && !error->empty()) {
        log(L"[box] mouse_disconnect failed: " + wide(*error));
        return errorObject(*error);
    }
    log(L"[box] disconnected");
    std::string statusError;
    mouseStatus(&statusError);
    return result;
}

json::Value Automation::mouseTestMove(std::string* error) {
    json::Value result = phone_.callJson("mouse_test_move", json::Value::object(), error);
    if(error && error->empty() && !result.at("sent").asBool()) *error="phone rejected movement";
    if (error && !error->empty()) {
        log(L"[box] mouse_test_move failed: " + wide(*error));
        return errorObject(*error);
    }
    log(L"[box] test move sent=" + std::to_wstring(result.at("sent").asBool()));
    return result;
}

json::Value Automation::mouseRawMove(int dx, int dy, std::string* error) {
    json::Value args = json::Value::object();
    args["dx"] = dx;
    args["dy"] = dy;
    json::Value result = phone_.callJson("mouse_raw_move", args, error);
    if(error && error->empty() && !result.at("sent").asBool()) *error="phone rejected movement";
    if (error && !error->empty()) {
        log(L"[box] mouse_raw_move failed: " + wide(*error));
        return errorObject(*error);
    }
    log(L"[box] raw move " + std::to_wstring(dx) + L"," + std::to_wstring(dy));
    return result;
}

std::wstring Automation::mouseSummary() const {
    std::lock_guard<std::mutex> lock(mouseMutex_);
    return mouseSummary_.empty() ? L"\u672a\u5237\u65b0" : mouseSummary_;
}

bool Automation::openTarget(const std::wstring& imagePath, std::string* error) {
    if (busy()) {
        if (error) *error = "busy: tuning or calibration running";
        return false;
    }
    std::string local;
    if (!scene_.open(imagePath, &local)) {
        log(L"[target] open failed: " + wide(local));
        if (error) *error = local;
        return false;
    }
    scene_.resetCamera();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        targetImage_ = imagePath;
    }
    log(L"[目标] 已打开 " + imagePath);
    return true;
}

void Automation::closeTarget() {
    stopTuning();
    scene_.close();
    log(L"[target] closed");
}

bool Automation::targetVisible() const { return scene_.visible(); }

std::wstring Automation::targetImage() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return targetImage_;
}

void Automation::setMotion(const std::string& pattern, double amplitude, double speed) {
    scene_.setMotion(pattern, amplitude, speed);
    log(L"[target] motion " + wide(pattern) + L", amplitude " + std::to_wstring(static_cast<int>(amplitude)) +
        L"，速度 " + std::to_wstring(static_cast<int>(speed * 100) / 100.0));
}

bool Automation::busy() const {
    return tuner_.running() || calibrationRunning_.load();
}

bool Automation::startCalibration(std::string* error) {
    if (busy()) {
        if (error) *error = "已有校准或调参任务在运行";
        return false;
    }
    if (!phone_.connected()) {
        if (error) *error = "请先连接手机 MCP";
        return false;
    }
    if (calibrationThread_.joinable()) calibrationThread_.join();
    calibrationRunning_ = true;
    calibrationThread_ = std::thread(&Automation::calibrationLoop, this);
    log(L"[calibrate] reading real pointer movement");
    return true;
}

void Automation::stopCalibration() {
    if (calibrationThread_.joinable()) calibrationThread_.join();
    calibrationRunning_ = false;
}

bool Automation::calibrating() const { return calibrationRunning_.load(); }

void Automation::calibrationLoop() {
    CalibrationResult result = calibratePointer(phone_, 12, 24);
    {
        std::lock_guard<std::mutex> lock(calibrationMutex_);
        calibration_ = result;
    }
    if (result.ok) {
        log(L"[校准] 完成：X " + std::to_wstring(result.pixelsPerUnitX) + L" px/单位，Y " +
            std::to_wstring(result.pixelsPerUnitY) + L" px/unit, residual " +
            std::to_wstring(result.residualX) + L"/" + std::to_wstring(result.residualY) +
            (result.acceleration ? L", acceleration detected" : L", linear"));
    } else {
        log(L"[calibrate] failed: " + wide(result.error));
    }
    calibrationRunning_ = false;
}

json::Value Automation::calibration() const {
    std::lock_guard<std::mutex> lock(calibrationMutex_);
    json::Value value = json::Value::object();
    value["ok"] = calibration_.ok;
    value["error"] = calibration_.error;
    value["running"] = calibrationRunning_.load();
    value["samples"] = calibration_.samples;
    value["pixelsPerUnitX"] = calibration_.pixelsPerUnitX;
    value["pixelsPerUnitY"] = calibration_.pixelsPerUnitY;
    value["residualX"] = calibration_.residualX;
    value["residualY"] = calibration_.residualY;
    value["acceleration"] = calibration_.acceleration;
    json::Value curve = json::Value::array();
    for (const CalibrationPoint& point : calibration_.curve) {
        json::Value item = json::Value::object();
        item["command"] = point.command;
        item["pixelsX"] = point.pixelsX;
        item["pixelsY"] = point.pixelsY;
        curve.push_back(std::move(item));
    }
    value["curve"] = curve;
    return value;
}

bool Automation::startTuning(const std::string& pattern, int durationMs, std::string* error) {
    if (busy()) {
        if (error) *error = "已有校准或调参任务在运行";
        return false;
    }
    if (!phone_.connected()) {
        if (error) *error = "请先连接手机 MCP";
        return false;
    }
    if (!scene_.visible()) {
        if (error) *error = "请先打开目标图片";
        return false;
    }
    Tuner::Logger logger = [this](const std::wstring& text) { log(text); };
    return tuner_.start(phone_, scene_, pattern, durationMs, logger, error);
}

void Automation::stopTuning() { tuner_.stop(); }
bool Automation::tuning() const { return tuner_.running(); }
json::Value Automation::tuningStatus() const { return tuner_.status(); }
std::vector<TuneRun> Automation::tuningResults() const { return tuner_.results(); }

std::wstring Automation::logs(std::size_t maxLines) const {
    std::lock_guard<std::mutex> lock(logMutex_);
    std::wstring out;
    const std::size_t start = logs_.size() > maxLines ? logs_.size() - maxLines : 0;
    for (std::size_t i = start; i < logs_.size(); ++i) {
        out += logs_[i];
        out += L"\n";
    }
    return out;
}

void Automation::log(const std::wstring& line) {
    std::lock_guard<std::mutex> lock(logMutex_);
    logs_.push_back(line);
    while (logs_.size() > 400) logs_.pop_front();
}

void Automation::registerServerTools() {
    std::vector<McpToolSpec> specs;

    specs.push_back(tool("pc_status", "LanStream desktop, phone link, target and tuning status.", schema()));

    {
        json::Value s = schema();
        property(s, "lines", "integer", "Max log lines, default 30.");
        specs.push_back(tool("pc_logs", "Read desktop automation logs.", s));
    }
    {
        json::Value s = schema();
        property(s, "host", "string", "Phone IP.");
        property(s, "port", "integer", "Phone MCP port, default 8765.");
        property(s, "token", "string", "Phone MCP token, optional.");
        s["required"] = json::Value::array();
        s["required"].push_back("host");
        s["properties"]["host"]["minLength"] = 1;
        s["properties"]["port"]["minimum"] = 1;
        s["properties"]["port"]["maximum"] = 65535;
        specs.push_back(tool("pc_phone_connect", "Connect phone MCP and list tools.", s));
    }
    {
        json::Value s = schema();
        property(s, "name", "string", "Phone tool name, e.g. mouse_status.");
        property(s, "arguments", "object", "Tool arguments object.");
        specs.push_back(tool("pc_phone_call", "Call a phone MCP tool.", s));
    }
    specs.push_back(tool("pc_mouse_status", "Mouse box link, output and USB device list.", schema()));
    {
        json::Value s = schema();
        property(s, "kind", "string", "makcu or kmbox");
        property(s, "ip", "string", "KMBoxNet IP");
        property(s, "port", "integer", "KMBoxNet port");
        property(s, "uuid", "string", "KMBoxNet UUID");
        specs.push_back(tool("pc_mouse_connect", "Connect MAKCU or KMBoxNet through the phone.", s));
    }
    specs.push_back(tool("pc_mouse_disconnect", "Disconnect the mouse box.", schema()));
    specs.push_back(tool("pc_mouse_test", "Send the phone built-in 48 px test move.", schema()));
    {
        json::Value s = schema();
        property(s, "dx", "integer", "relative X");
        property(s, "dy", "integer", "relative Y");
        specs.push_back(tool("pc_mouse_move", "Send a raw relative move (output must be off).", s));
    }
    {
        json::Value s = schema();
        property(s, "path", "string", "Absolute target image path.");
        specs.push_back(tool("pc_target_open", "Show the target image window with camera-like pan.", s));
    }
    {
        json::Value s = schema();
        property(s, "pattern", "string", motionNames);
        property(s, "amplitude", "number", "Amplitude 0..400 px, default 120 or 44 for mixed.");
        property(s, "speed", "number", "Cycles per second 0.05..4, default 0.8 or 0.15625 for mixed.");
        specs.push_back(tool("pc_target_motion", "Set target motion pattern.", s));
    }
    specs.push_back(tool("pc_target_close", "Close the target image window.", schema()));
    specs.push_back(tool("pc_calibrate_start", "Calibrate real pointer sensitivity.", schema()));
    specs.push_back(tool("pc_calibrate_status", "Read pointer calibration result.", schema()));
    {
        json::Value s = schema();
        property(s, "pattern", "string", motionNames);
        property(s, "durationMs", "integer", "Sample time per point in ms, 800..15000, mixed minimum 6400.");
        specs.push_back(tool("pc_tune_start", "Scan parameters and score on the real target.", s));
    }
    specs.push_back(tool("pc_tune_stop", "Stop auto tuning.", schema()));
    specs.push_back(tool("pc_tune_status", "Read auto tuning progress and results.", schema()));

    if(registerJobs) registerJobs(server_,specs);
    server_.setTools(std::move(specs));

    server_.setHandler("pc_status", [this](const json::Value&) {
        json::Value value = json::Value::object();
        value["phoneConnected"] = phone_.connected();
        value["phoneHost"] = phone_.host();
        value["phonePort"] = phone_.port();
        value["phoneTools"] = toolCount();
        value["serverRunning"] = server_.running();
        value["serverUrl"] = serverUrl();
        value["targetVisible"] = scene_.visible();
        value["targetImage"] = narrow(targetImage());
        value["tuner"] = tuner_.status();
        value["calibration"] = calibration();
        return value;
    });
    server_.setHandler("pc_logs", [this](const json::Value& args) {
        const int lines = static_cast<int>(args.at("lines").asInt(30));
        json::Value value = json::Value::object();
        value["text"] = narrow(logs(static_cast<std::size_t>(std::clamp(lines, 1, 200))));
        return value;
    });
    server_.setHandler("pc_phone_connect", [this](const json::Value& args) {
        std::string error;
        const auto& port = args.at("port");
        if (args.contains("port") && (!port.isNumber() || port.asDouble() < 1 ||
            port.asDouble() > 65535 || std::floor(port.asDouble()) != port.asDouble()))
            return errorObject("手机 MCP 端口必须是 1–65535 的整数");
        const bool ok = connectPhone(args.at("host").asString(),
                                     static_cast<int>(port.asInt(8765)),
                                     args.at("token").asString(), &error);
        if (!ok) return errorObject(error);
        json::Value value = json::Value::object();
        value["ok"] = true;
        value["tools"] = toolCount();
        return value;
    });
    server_.setHandler("pc_mouse_status", [this](const json::Value&) {
        std::string error;
        json::Value result = mouseStatus(&error);
        if (!error.empty()) return errorObject(error);
        json::Value value = json::Value::object();
        value["ok"] = true;
        value["result"] = result;
        return value;
    });
    server_.setHandler("pc_mouse_connect", [this](const json::Value& args) {
        std::string error;
        json::Value result = mouseConnect(args.at("kind").asString("makcu"),
                                          args.at("ip").asString(""),
                                          static_cast<int>(args.at("port").asInt(8888)),
                                          args.at("uuid").asString(""), &error);
        if (!error.empty()) return errorObject(error);
        json::Value value = json::Value::object();
        value["ok"] = true;
        value["result"] = result;
        return value;
    });
    server_.setHandler("pc_mouse_disconnect", [this](const json::Value&) {
        std::string error;
        json::Value result = mouseDisconnect(&error);
        if (!error.empty()) return errorObject(error);
        json::Value value = json::Value::object();
        value["ok"] = true;
        value["result"] = result;
        return value;
    });
    server_.setHandler("pc_mouse_test", [this](const json::Value&) {
        std::string error;
        json::Value result = mouseTestMove(&error);
        if (!error.empty()) return errorObject(error);
        json::Value value = json::Value::object();
        value["ok"] = true;
        value["result"] = result;
        return value;
    });
    server_.setHandler("pc_mouse_move", [this](const json::Value& args) {
        std::string error;
        json::Value result = mouseRawMove(static_cast<int>(args.at("dx").asInt()),
                                          static_cast<int>(args.at("dy").asInt()), &error);
        if (!error.empty()) return errorObject(error);
        json::Value value = json::Value::object();
        value["ok"] = true;
        value["result"] = result;
        return value;
    });
    server_.setHandler("pc_phone_call", [this](const json::Value& args) {
        LARGE_INTEGER entry{}; QueryPerformanceCounter(&entry);
        std::string error;
        const json::Value result = phone_.callJson(args.at("name").asString(),
                                                   args.at("arguments").isObject()?args.at("arguments"):json::Value::object(), &error);
        if (!error.empty()) return errorObject(error);
        json::Value value = json::Value::object();
        value["ok"] = true;
        value["result"] = result;
        if (args.at("name").asString()=="mouse_raw_move") {
            const auto& t=McpClient::timing;
            value["entryQpc"]=entry.QuadPart;
            value["beginQpc"]=t.begin;
            value["sendQpc"]=t.send;
            value["sentQpc"]=t.sent;
            value["headersQpc"]=t.headers;
            value["phonePeekNs"]=t.peekNs;
            value["phoneFirstNs"]=t.firstNs;
            value["phoneDispatchNs"]=t.dispatchNs;
        }
        return value;
    });
    server_.setHandler("pc_target_open", [this](const json::Value& args) {
        std::string error;
        if (!openTarget(wide(args.at("path").asString()), &error)) return errorObject(error);
        json::Value value = json::Value::object();
        value["ok"] = true;
        return value;
    });
    server_.setHandler("pc_target_motion", [this](const json::Value& args) {
        if(busy())return errorObject("automation in progress");
        if(!validMotion(args.at("pattern").asString(""))) return errorObject("unknown target motion");
        for(auto key:{"amplitude","speed"}) if(args.contains(key) && !args.at(key).isNumber())return errorObject("numeric motion values required");
        auto name=args.at("pattern").asString();
        double amplitude=args.at("amplitude").asDouble(name=="mixed"?44:120);
        double speed=args.at("speed").asDouble(name=="mixed"?1./6.4:.8);
        if(!std::isfinite(speed) || !std::isfinite(amplitude) || amplitude<0 || amplitude>400 || speed<.05 || speed>4)
            return errorObject("amplitude 0..400 and speed 0.05..4 required");
        if(!scene_.visible())return errorObject("open a target image first");
        setMotion(name,amplitude,speed);
        json::Value value = json::Value::object();
        value["ok"] = true;
        return value;
    });
    server_.setHandler("pc_target_close", [this](const json::Value&) {
        closeTarget();
        json::Value value = json::Value::object();
        value["ok"] = true;
        return value;
    });
    server_.setHandler("pc_calibrate_start", [this](const json::Value&) {
        std::string error;
        if (!startCalibration(&error)) return errorObject(error);
        json::Value value = json::Value::object();
        value["ok"] = true;
        return value;
    });
    server_.setHandler("pc_calibrate_status", [this](const json::Value&) { return calibration(); });
    server_.setHandler("pc_tune_start", [this](const json::Value& args) {
        std::string error;
        if(args.contains("pattern") && !args.at("pattern").isString())return errorObject("expected pattern string");
        if(args.contains("durationMs") && (!args.at("durationMs").isNumber() ||
             args.at("durationMs").asDouble()<800 || args.at("durationMs").asDouble()>15000 ||
             std::floor(args.at("durationMs").asDouble())!=args.at("durationMs").asDouble()))
             return errorObject("durationMs must be an integer in 800..15000");
        if (!startTuning(args.at("pattern").asString("drift"),
                         static_cast<int>(args.at("durationMs").asInt(2500)), &error))
            return errorObject(error);
        json::Value value = json::Value::object();
        value["ok"] = true;
        return value;
    });
    server_.setHandler("pc_tune_stop", [this](const json::Value&) {
        stopTuning();
        json::Value value = json::Value::object();
        value["ok"] = true;
        return value;
    });
    server_.setHandler("pc_tune_status", [this](const json::Value&) { return tuner_.status(); });
}

} // namespace automation

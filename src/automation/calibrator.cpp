#include "calibrator.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cmath>

namespace automation {
namespace {

void centerPointer() {
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    SetCursorPos((work.left + work.right) / 2, (work.top + work.bottom) / 2);
    Sleep(80);
}

bool rawMove(McpClient& phone, int dx, int dy, std::string* error) {
    json::Value args = json::Value::object();
    args["dx"] = dx;
    args["dy"] = dy;
    if(!phone.callJson("mouse_raw_move", args, error).at("sent").asBool() && error->empty()) *error="command rejected";
    return error->empty();
}

double measure(McpClient& phone, int dx, int dy, std::string* error) {
    POINT before{};
    GetCursorPos(&before);
    if (!rawMove(phone, dx, dy, error)) return 0;
    Sleep(45);
    POINT after{};
    GetCursorPos(&after);
    return dx != 0 ? static_cast<double>(after.x - before.x)
                   : static_cast<double>(after.y - before.y);
}

} // namespace

CalibrationResult calibratePointer(McpClient& phone, int steps, int stepPixels) {
    CalibrationResult result;
    if (!phone.connected()) {
        result.error = "phone MCP is not connected";
        return result;
    }
    POINT original{};
    GetCursorPos(&original);
    struct Restore { POINT p; ~Restore() { SetCursorPos(p.x,p.y); } } restore{original};
    (void)steps;
    (void)stepPixels;

    std::string error;
    if(phone.callJson("mouse_status",json::Value::object(),&error).at("output").asBool(true)){
        result.error="请先在手机关闭输出";return result;
    }
    json::Value output = json::Value::object();
    output["enabled"] = false;
    phone.callJson("mouse_output", output, &error);
    if (!error.empty()) {
        result.error = "cannot disable aim output: " + error;
        return result;
    }

    json::Value status = phone.callJson("mouse_status", json::Value::object(), &error);
    if (!error.empty() || !status.at("connected").asBool(false)) {
        result.error = error.empty() ? "mouse box is not connected" : error;
        return result;
    }

    const int commands[] = {2, 4, 6, 8, 12};
    double slopeX = 0, slopeY = 0;
    double weight = 0;
    for (int command : commands) {
        double sumX = 0, sumY = 0;
        for (int i = 0; i < 3; ++i) {
            centerPointer();
            sumX += measure(phone, command, 0, &error);
            if (!error.empty()) break;
            centerPointer();
            sumY += measure(phone, 0, command, &error);
            if (!error.empty()) break;
        }
        if (!error.empty()) break;
        CalibrationPoint point;
        point.command = command;
        point.pixelsX = sumX / 3.0;
        point.pixelsY = sumY / 3.0;
        result.curve.push_back(point);
        slopeX += point.command * point.pixelsX;
        slopeY += point.command * point.pixelsY;
        weight += static_cast<double>(point.command) * point.command;
    }
    if (!error.empty()) {
        result.error = error;
        return result;
    }
    if (weight <= 0) {
        result.error = "no calibration samples";
        return result;
    }
    result.pixelsPerUnitX = slopeX / weight;
    result.pixelsPerUnitY = slopeY / weight;

    double errorX = 0, errorY = 0;
    for (const CalibrationPoint& point : result.curve) {
        const double dx = point.pixelsX - result.pixelsPerUnitX * point.command;
        const double dy = point.pixelsY - result.pixelsPerUnitY * point.command;
        errorX += dx * dx;
        errorY += dy * dy;
    }
    result.residualX = std::sqrt(errorX / result.curve.size());
    result.residualY = std::sqrt(errorY / result.curve.size());
    if (result.curve.size() >= 2) {
        const CalibrationPoint& low = result.curve.front();
        const CalibrationPoint& high = result.curve.back();
        const double lowSlope = low.pixelsX / low.command;
        const double highSlope = high.pixelsX / high.command;
        result.acceleration = lowSlope > 0 && highSlope / lowSlope > 1.2;
    }

    result.samples = static_cast<int>(result.curve.size()) * 6;
    result.ok = result.pixelsPerUnitX > 0 && result.pixelsPerUnitY > 0;
    if (!result.ok) result.error = "pointer did not move; check the box and OS pointer";
    return result;
}

} // namespace automation

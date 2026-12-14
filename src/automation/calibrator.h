#pragma once
#ifndef ETHER_STREAM_AUTOMATION_CALIBRATOR_H
#define ETHER_STREAM_AUTOMATION_CALIBRATOR_H

#include "mcp_client.h"

#include <string>
#include <vector>

namespace automation {

struct CalibrationPoint {
    int command = 0;
    double pixelsX = 0;
    double pixelsY = 0;
};

struct CalibrationResult {
    bool ok = false;
    std::string error;
    int samples = 0;
    double pixelsPerUnitX = 0;
    double pixelsPerUnitY = 0;
    double residualX = 0;
    double residualY = 0;
    bool acceleration = false;
    std::vector<CalibrationPoint> curve;
};

// Moves the real pointer through the phone transport and reads back the
// Windows cursor, so the result covers MAKCU/KMBoxNet + OS pointer settings.
CalibrationResult calibratePointer(McpClient& phone, int steps = 12, int stepPixels = 24);

} // namespace automation

#endif

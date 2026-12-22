// Merges the RAW shots of one scan into a single sharper image, covering everything the shots saw.
// No Android code here, so it can be built and tested on any computer.
#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct Shot {
    std::string file;
    int position;        // Frames with the same number were taken from the same spot.
    double right, up;    // Rough phone position in cm, as seen on screen.
    double distance;     // Rough distance to the surface in cm.
};

struct MergeStats {
    int positions = 0, positionsUsed = 0, framesUsed = 0;
    int width = 0, height = 0;   // Upright output size.
    double scale = 1;
    bool whiteFromFlash = false; // The files had no usable white balance.
    int crop[4] = {0, 0, 0, 0};  // Suggested crop to the main texture: left, top, width, height in output pixels.
    int mapWidth = 0, mapHeight = 0;   // Upright size of the normal and height maps.
    double mmPerMapPixel = 0;
    double heightRange = 0;      // Millimeters between height 0 and 65535.
    bool mapsGuessed = false;    // Too few positions to measure relief, so it is guessed from brightness.
};

class Merger {
public:
    Merger();
    ~Merger();
    // Lines everything up. Returns an empty string, or a message for the user.
    std::string prepare(const std::vector<Shot>& shots, double focalPx);
    const MergeStats& stats() const;
    // Writes upright RGBA pixels. merged = false uses only one frame for each spot, for comparison.
    void render(bool merged, uint8_t* rgba, size_t strideBytes);
    // Normal map (RGBA, OpenGL style, green points up) and 16 bit height map, both upright.
    void maps(uint8_t* rgba, size_t strideBytes, uint16_t* height) const;
    std::atomic<int> progress{0};      // 0 to 1000
    std::atomic<bool> cancelled{false};
private:
    struct Impl;
    std::unique_ptr<Impl> p;
};

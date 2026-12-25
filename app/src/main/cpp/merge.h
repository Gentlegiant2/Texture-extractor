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
    double exposure = 0; // Exposure time x ISO, 0 if unknown.
};

// The shine sweep and the flash-off photos. See shrink.h for how a frame is stored.
struct SweepFile {
    struct Moving { size_t index; double right, up, exposure; };
    struct Dark { std::string file; int position; double exposure; };
    std::string file;
    int width = 0, height = 0;   // Green pixels per frame.
    size_t bytes = 0;            // Bytes per frame.
    std::vector<Moving> frames;
    std::vector<Dark> darks;
};

// How the lens draws a picture, in full RAW pixels, as Android reports it.
struct Lens {
    double focal = 2829;
    double cx = 0, cy = 0;       // 0 means the middle of the picture.
    double k[5] = {0, 0, 0, 0, 0};   // Three radial and two tangential distortion numbers.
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
    double roughness = 1;        // Typical roughness, 0 mirror to 1 matte.
    double roughnessMeasured = 0;    // Share of the scan where the glare was seen well enough to measure it.
    double steepness = 0;        // Usual slope of the relief, where 1 is 45 degrees.
    int sweepUsed = 0;           // Sweep frames that found their place.
    double roomShare = 0;        // Share of the light in the photos that the room gave and not the flash.
    double shapeFromAngles = 0;  // How much of the relief was measured from the shots' angles instead of the light.
    bool lensCorrected = false;  // The reported lens distortion made the shots fit together better.
    bool mapsGuessed = false;    // Too few positions to measure relief, so it is guessed from brightness.
};

class Merger {
public:
    Merger();
    ~Merger();
    // Lines everything up. Returns an empty string, or a message for the user.
    std::string prepare(const std::vector<Shot>& shots, const Lens& lens, const SweepFile& sweep = {});
    const MergeStats& stats() const;
    // Writes upright RGBA pixels. merged = false uses only one frame for each spot, for comparison.
    void render(bool merged, uint8_t* rgba, size_t strideBytes);
    // Normal map (RGBA, OpenGL style, green points up), 16 bit height map and 8 bit roughness, all upright.
    void maps(uint8_t* rgba, size_t strideBytes, uint16_t* height, uint8_t* rough) const;
    std::atomic<int> progress{0};      // 0 to 1000
    std::atomic<bool> cancelled{false};
    /** Set before prepare. The new way measures relief from the flash's own light (the flash-off photo taken away) and
     *  leaves it flat where the room drowns the flash. Off measures it as version 0.16 did. */
    bool newMethod = true;
    /** Set before prepare. False for photos lit by the room alone: nothing is read from the light then, the shape comes
     *  from the shots' angles and shine is left at one value. */
    bool flash = true;
    /** Heights, in pixels, that best agree with these slopes (rise per pixel to the right and downwards), pulled towards
     *  flat by "sure". Only the AI normals use this from outside (ai.h). */
    static std::vector<float> integrateSlopes(std::vector<float> gx, std::vector<float> gy, int w, int h, float sure);
private:
    struct Impl;
    std::unique_ptr<Impl> p;
};

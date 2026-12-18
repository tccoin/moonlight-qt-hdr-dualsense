#pragma once

#include <cstdint>
#include <memory>

class DualSenseHapticAudio
{
public:
    DualSenseHapticAudio();
    ~DualSenseHapticAudio();

    void start();
    bool submitFrame(uint16_t sequence, const int8_t pcm[64]);
    void stop();

private:
    struct Impl;
    std::unique_ptr<Impl> m_Impl;
};

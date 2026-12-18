#include "dualsensehapticaudio.h"

#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#include <SDL.h>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/hid/IOHIDManager.h>
#endif

struct DualSenseHapticAudio::Impl
{
    struct Frame {
        uint16_t sequence;
        std::array<int8_t, 64> pcm;
    };

    std::mutex mutex;
    std::condition_variable condition;
    std::deque<Frame> frames;
    std::thread worker;
    bool running = false;
    bool stopping = false;
    bool hasReceivedSequence = false;
    uint16_t lastReceivedSequence = 0;
    bool hasPlayedSequence = false;
    uint16_t lastPlayedSequence = 0;
    bool streamActive = false;
    bool hapticWasUsed = false;
    bool loggedSuccessfulOutput = false;

#ifdef __APPLE__
    IOHIDManagerRef manager = nullptr;
    IOHIDDeviceRef device = nullptr;
    uint8_t reportCounter = 0;
#endif

    static bool isSilent(const std::array<int8_t, 64>& pcm)
    {
        return std::all_of(pcm.cbegin(), pcm.cend(), [](int8_t sample) { return sample == 0; });
    }

    static int peak(const std::array<int8_t, 64>& pcm)
    {
        int result = 0;
        for (int8_t sample : pcm) {
            result = std::max(result, std::abs(static_cast<int>(sample)));
        }
        return result;
    }

    void enqueueLatest(const Frame& frame)
    {
        if (frames.size() == 3) {
            frames.pop_front();
        }
        frames.push_back(frame);
    }

    bool submit(uint16_t sequence, const int8_t pcm[64])
    {
        Frame frame = {};
        frame.sequence = sequence;
        std::copy(pcm, pcm + frame.pcm.size(), frame.pcm.begin());

        std::lock_guard<std::mutex> lock(mutex);
        if (!running || stopping) {
            return false;
        }

        if (hasReceivedSequence) {
            const uint16_t sequenceDelta = static_cast<uint16_t>(sequence - lastReceivedSequence);
            if (sequenceDelta == 0 || sequenceDelta >= 0x8000) {
                SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION,
                             "Dropping stale DualSense haptic frame seq=%u", sequence);
                return false;
            }
        }

        hasReceivedSequence = true;
        lastReceivedSequence = sequence;

        if (isSilent(frame.pcm)) {
            if (streamActive) {
                // Replace any queued stale audio with two explicit stop blocks.
                frames.clear();
                frame.sequence = sequence;
                enqueueLatest(frame);
                frame.sequence = static_cast<uint16_t>(sequence + 1);
                enqueueLatest(frame);
                streamActive = false;
            }
            condition.notify_one();
            return true;
        }

        streamActive = true;
        hapticWasUsed = true;
        enqueueLatest(frame);
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "DualSense haptic audio received: seq=%u peak=%d",
                    sequence, peak(frame.pcm));
        condition.notify_one();
        return true;
    }

    void start()
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (running) {
            return;
        }
        stopping = false;
        hasReceivedSequence = false;
        hasPlayedSequence = false;
        streamActive = false;
        hapticWasUsed = false;
        loggedSuccessfulOutput = false;
        running = true;
        worker = std::thread([this] { run(); });
    }

    void stop()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!running) {
                return;
            }

            frames.clear();
            if (hapticWasUsed) {
                Frame silence = {};
                silence.sequence = static_cast<uint16_t>(lastReceivedSequence + 1);
                enqueueLatest(silence);
                silence.sequence++;
                enqueueLatest(silence);
            }
            streamActive = false;
            stopping = true;
            condition.notify_one();
        }

        if (worker.joinable()) {
            worker.join();
        }

        std::lock_guard<std::mutex> lock(mutex);
        frames.clear();
        running = false;
        stopping = false;
        hasReceivedSequence = false;
        hasPlayedSequence = false;
        hapticWasUsed = false;
    }

#ifdef __APPLE__
    static bool hasIntegerProperty(IOHIDDeviceRef candidate, CFStringRef key, int expectedValue)
    {
        CFTypeRef property = IOHIDDeviceGetProperty(candidate, key);
        if (property == nullptr || CFGetTypeID(property) != CFNumberGetTypeID()) {
            return false;
        }

        int value = 0;
        return CFNumberGetValue(static_cast<CFNumberRef>(property), kCFNumberIntType, &value) &&
               value == expectedValue;
    }

    bool openDevice()
    {
        if (device != nullptr) {
            return true;
        }

        if (manager == nullptr) {
            manager = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);
            if (manager == nullptr) {
                SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "IOHIDManagerCreate failed for DualSense haptic audio");
                return false;
            }

            // Filter by VID, PID and Bluetooth transport after enumeration.
            IOHIDManagerSetDeviceMatching(manager, nullptr);

            IOReturn status = IOHIDManagerOpen(manager, kIOHIDOptionsTypeNone);
            if (status != kIOReturnSuccess) {
                SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                            "IOHIDManagerOpen for DualSense returned 0x%08x", status);
                CFRelease(manager);
                manager = nullptr;
                return false;
            }
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "IOHIDManagerOpen for DualSense returned 0x0");
        }

        CFSetRef devices = IOHIDManagerCopyDevices(manager);
        if (devices == nullptr) {
            return false;
        }

        const CFIndex count = CFSetGetCount(devices);
        std::vector<const void*> values(static_cast<size_t>(count));
        const CFIndex boundedCount = count;
        CFSetGetValues(devices, values.data());

        bool opened = false;
        for (CFIndex i = 0; i < boundedCount; ++i) {
            IOHIDDeviceRef candidate = reinterpret_cast<IOHIDDeviceRef>(const_cast<void*>(values[i]));
            if (!hasIntegerProperty(candidate, CFSTR("VendorID"), 0x054c) ||
                    !hasIntegerProperty(candidate, CFSTR("ProductID"), 0x0ce6)) {
                continue;
            }

            CFStringRef transport = static_cast<CFStringRef>(IOHIDDeviceGetProperty(candidate, CFSTR("Transport")));
            if (transport == nullptr || CFStringCompare(transport, CFSTR("Bluetooth"),
                                                        kCFCompareCaseInsensitive) != kCFCompareEqualTo) {
                continue;
            }

            const IOReturn status = IOHIDDeviceOpen(candidate, kIOHIDOptionsTypeNone);
            if (status == kIOReturnSuccess) {
                device = reinterpret_cast<IOHIDDeviceRef>(const_cast<void*>(CFRetain(candidate)));
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "IOHIDDeviceOpen(shared) for DualSense returned 0x0 (Bluetooth)");
                opened = true;
                break;
            }
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "IOHIDDeviceOpen(shared) for DualSense returned 0x%08x", status);
        }

        CFRelease(devices);
        if (!opened) {
            SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION,
                         "No Bluetooth DualSense HID device is currently available");
        }
        return opened;
    }

    void closeDevice()
    {
        if (device != nullptr) {
            IOHIDDeviceClose(device, kIOHIDOptionsTypeNone);
            CFRelease(device);
            device = nullptr;
        }
    }

    static uint32_t crc32(const uint8_t* data, size_t length)
    {
        uint32_t crc = ~uint32_t(0xeada2d49);
        for (size_t i = 0; i < length; ++i) {
            crc ^= data[i];
            for (int bit = 0; bit < 8; ++bit) {
                crc = (crc & 1) ? (crc >> 1) ^ 0xedb88320 : crc >> 1;
            }
        }
        return ~crc;
    }

    bool sendFrame(const Frame& frame)
    {
        if (!openDevice()) {
            return false;
        }

        std::array<uint8_t, 142> report = {};
        report[0] = 0x32;
        report[1] = 0x00;
        report[2] = 0x91;
        report[3] = 0x07;
        report[4] = 0xfe;
        report[9] = 0xff;
        report[10] = reportCounter++;
        report[11] = 0x92;
        report[12] = 0x40;
        for (size_t i = 0; i < frame.pcm.size(); ++i) {
            report[13 + i] = static_cast<uint8_t>(frame.pcm[i]);
        }
        const uint32_t crc = crc32(report.data(), 138);
        report[138] = static_cast<uint8_t>(crc);
        report[139] = static_cast<uint8_t>(crc >> 8);
        report[140] = static_cast<uint8_t>(crc >> 16);
        report[141] = static_cast<uint8_t>(crc >> 24);

        const IOReturn status = IOHIDDeviceSetReport(device, kIOHIDReportTypeOutput, 0x32,
                                                      report.data(), report.size());
        if (status != kIOReturnSuccess) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "IOHIDDeviceSetReport report=0x32 seq=%u returned 0x%08x",
                        frame.sequence, status);
            closeDevice();
            return false;
        }
        if (!loggedSuccessfulOutput) {
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "IOHIDDeviceSetReport report=0x32 succeeded (first write)");
            loggedSuccessfulOutput = true;
        }
        return true;
    }

    void run()
    {
        while (true) {
            Frame frame = {};
            {
                std::unique_lock<std::mutex> lock(mutex);
                condition.wait(lock, [this] { return stopping || !frames.empty(); });
                if (frames.empty() && stopping) {
                    break;
                }
                frame = frames.front();
                frames.pop_front();
            }

#ifdef __APPLE__
            if (hasPlayedSequence && !isSilent(frame.pcm)) {
                const uint16_t sequenceDelta = static_cast<uint16_t>(frame.sequence - lastPlayedSequence);
                if (sequenceDelta > 1 && sequenceDelta < 0x8000) {
                    Frame silence = {};
                    silence.sequence = static_cast<uint16_t>(frame.sequence - 1);
                    if (!sendFrame(silence)) {
                        std::lock_guard<std::mutex> lock(mutex);
                        frames.clear();
                        streamActive = false;
                        continue;
                    }
                }
            }
#endif
            if (!sendFrame(frame)) {
                std::lock_guard<std::mutex> lock(mutex);
                frames.clear();
                streamActive = false;
                continue;
            }

            {
                std::lock_guard<std::mutex> lock(mutex);
                hasPlayedSequence = true;
                lastPlayedSequence = frame.sequence;
                if (isSilent(frame.pcm) && frames.empty()) {
                    hapticWasUsed = false;
                }
            }
        }

        closeDevice();
        if (manager != nullptr) {
            IOHIDManagerClose(manager, kIOHIDOptionsTypeNone);
            CFRelease(manager);
            manager = nullptr;
        }
    }
#else
    bool sendFrame(const Frame&) { return false; }
    void run() {}
#endif
};

DualSenseHapticAudio::DualSenseHapticAudio() : m_Impl(new Impl) {}

DualSenseHapticAudio::~DualSenseHapticAudio()
{
    stop();
}

void DualSenseHapticAudio::start()
{
    m_Impl->start();
}

bool DualSenseHapticAudio::submitFrame(uint16_t sequence, const int8_t pcm[64])
{
    return m_Impl->submit(sequence, pcm);
}

void DualSenseHapticAudio::stop()
{
    m_Impl->stop();
}

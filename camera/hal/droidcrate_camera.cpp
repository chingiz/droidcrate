// AIDL camera provider for the droidcrate box: a back and a front camera that show a
// test pattern (a face-shaped oval and a moving bar).
//
// Streams: preview (IMPLEMENTATION_DEFINED, filled as RGBA_8888), RGBA_8888, YUV_420_888
// and JPEG (BLOB), up to three processed streams plus one JPEG at once, which covers
// CameraX Preview + ImageAnalysis + ImageCapture. YUV and BLOB buffers only allocate
// because droidcrate's gralloc wrapper (dc_gralloc.c) sits in front of redroid's gralloc;
// they are NV21 with the layout at the end of the buffer (dc_layout.h).

#include <android/binder_ibinder.h>
#include <android/hardware_buffer.h>
#include <android/log.h>

#include <aidl/android/hardware/camera/device/BnCameraDevice.h>
#include <aidl/android/hardware/camera/device/BnCameraDeviceSession.h>
#include <aidl/android/hardware/camera/provider/BnCameraProvider.h>
#include <aidl/android/hardware/graphics/common/BufferUsage.h>
#include <aidl/android/hardware/graphics/common/Dataspace.h>
#include <aidl/android/hardware/graphics/common/PixelFormat.h>

#include <dlfcn.h>
#include <poll.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "dc_layout.h"

using ::aidl::android::hardware::camera::common::CameraResourceCost;
using ::aidl::android::hardware::camera::common::VendorTagSection;
using ::aidl::android::hardware::camera::device::BnCameraDevice;
using ::aidl::android::hardware::camera::device::BnCameraDeviceSession;
using ::aidl::android::hardware::camera::device::BufferCache;
using ::aidl::android::hardware::camera::device::BufferStatus;
using ::aidl::android::hardware::camera::device::CameraMetadata;
using ::aidl::android::hardware::camera::device::CameraOfflineSessionInfo;
using ::aidl::android::hardware::camera::device::CaptureRequest;
using ::aidl::android::hardware::camera::device::CaptureResult;
using ::aidl::android::hardware::camera::device::ErrorCode;
using ::aidl::android::hardware::camera::device::ErrorMsg;
using ::aidl::android::hardware::camera::device::ConfigureStreamsRet;
using ::aidl::android::hardware::camera::device::HalStream;
using ::aidl::android::hardware::camera::device::ICameraDevice;
using ::aidl::android::hardware::camera::device::ICameraDeviceCallback;
using ::aidl::android::hardware::camera::device::ICameraDeviceSession;
using ::aidl::android::hardware::camera::device::ICameraInjectionSession;
using ::aidl::android::hardware::camera::device::ICameraOfflineSession;
using ::aidl::android::hardware::camera::device::NotifyMsg;
using ::aidl::android::hardware::camera::device::RequestTemplate;
using ::aidl::android::hardware::camera::device::ShutterMsg;
using ::aidl::android::hardware::camera::device::Stream;
using ::aidl::android::hardware::camera::device::StreamBuffer;
using ::aidl::android::hardware::camera::device::StreamConfiguration;
using ::aidl::android::hardware::camera::device::StreamType;
using ::aidl::android::hardware::camera::provider::BnCameraProvider;
using ::aidl::android::hardware::camera::provider::CameraIdAndStreamCombination;
using ::aidl::android::hardware::camera::provider::ConcurrentCameraIdCombination;
using ::aidl::android::hardware::camera::provider::ICameraProviderCallback;
using ::aidl::android::hardware::common::fmq::MQDescriptor;
using ::aidl::android::hardware::common::fmq::SynchronizedReadWrite;
using ::aidl::android::hardware::graphics::common::BufferUsage;
using ::aidl::android::hardware::graphics::common::Dataspace;
using ::aidl::android::hardware::graphics::common::PixelFormat;
using ::ndk::ScopedAStatus;

#define LOG_TAG "DroidcrateCam"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace {

constexpr char kServiceName[] = "android.hardware.camera.provider.ICameraProvider/internal/0";
constexpr int kSensorW = 1920;  // 4:3 landscape sensor, like a phone's
constexpr int kSensorH = 1440;
constexpr int kCreateClone = 3;
constexpr int64_t kFrameNs = 33333333;      // 30 fps
constexpr int64_t kJpegStallNs = 100000000;  // JPEG stall reported to the framework
constexpr int32_t kJpegMaxSize = 4 * 1024 * 1024;
constexpr int kMaxProcessedStreams = 3;
constexpr int kMaxStallingStreams = 1;

constexpr uint32_t TAG_COLOR_CORRECTION_MODE = 0;
constexpr uint32_t TAG_COLOR_CORRECTION_ABERRATION_MODE = 3;
constexpr uint32_t TAG_COLOR_CORRECTION_AVAILABLE_ABERRATION_MODES = 4;
constexpr uint32_t TAG_CONTROL_AE_ANTIBANDING_MODE = 65536;
constexpr uint32_t TAG_CONTROL_AE_EXPOSURE_COMPENSATION = 65537;
constexpr uint32_t TAG_CONTROL_AE_LOCK = 65538;
constexpr uint32_t TAG_CONTROL_AE_MODE = 65539;
constexpr uint32_t TAG_CONTROL_AE_TARGET_FPS_RANGE = 65541;
constexpr uint32_t TAG_CONTROL_AE_PRECAPTURE_TRIGGER = 65542;
constexpr uint32_t TAG_CONTROL_AF_MODE = 65543;
constexpr uint32_t TAG_CONTROL_AF_TRIGGER = 65545;
constexpr uint32_t TAG_CONTROL_AWB_LOCK = 65546;
constexpr uint32_t TAG_CONTROL_AWB_MODE = 65547;
constexpr uint32_t TAG_CONTROL_CAPTURE_INTENT = 65549;
constexpr uint32_t TAG_CONTROL_EFFECT_MODE = 65550;
constexpr uint32_t TAG_CONTROL_MODE = 65551;
constexpr uint32_t TAG_CONTROL_SCENE_MODE = 65552;
constexpr uint32_t TAG_CONTROL_VIDEO_STABILIZATION_MODE = 65553;
constexpr uint32_t TAG_CONTROL_AE_AVAILABLE_ANTIBANDING_MODES = 65554;
constexpr uint32_t TAG_CONTROL_AE_AVAILABLE_MODES = 65555;
constexpr uint32_t TAG_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES = 65556;
constexpr uint32_t TAG_CONTROL_AE_COMPENSATION_RANGE = 65557;
constexpr uint32_t TAG_CONTROL_AE_COMPENSATION_STEP = 65558;
constexpr uint32_t TAG_CONTROL_AF_AVAILABLE_MODES = 65559;
constexpr uint32_t TAG_CONTROL_AVAILABLE_EFFECTS = 65560;
constexpr uint32_t TAG_CONTROL_AVAILABLE_SCENE_MODES = 65561;
constexpr uint32_t TAG_CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES = 65562;
constexpr uint32_t TAG_CONTROL_AWB_AVAILABLE_MODES = 65563;
constexpr uint32_t TAG_CONTROL_MAX_REGIONS = 65564;
constexpr uint32_t TAG_CONTROL_AE_STATE = 65567;
constexpr uint32_t TAG_CONTROL_AF_STATE = 65568;
constexpr uint32_t TAG_CONTROL_AWB_STATE = 65570;
constexpr uint32_t TAG_CONTROL_AE_LOCK_AVAILABLE = 65572;
constexpr uint32_t TAG_CONTROL_AWB_LOCK_AVAILABLE = 65573;
constexpr uint32_t TAG_CONTROL_AVAILABLE_MODES = 65574;
constexpr uint32_t TAG_EDGE_MODE = 196608;
constexpr uint32_t TAG_EDGE_AVAILABLE_EDGE_MODES = 196610;
constexpr uint32_t TAG_FLASH_MODE = 262146;
constexpr uint32_t TAG_FLASH_STATE = 262149;
constexpr uint32_t TAG_FLASH_INFO_AVAILABLE = 327680;
constexpr uint32_t TAG_HOT_PIXEL_MODE = 393216;
constexpr uint32_t TAG_HOT_PIXEL_AVAILABLE_HOT_PIXEL_MODES = 393217;
constexpr uint32_t TAG_JPEG_ORIENTATION = 458755;
constexpr uint32_t TAG_JPEG_QUALITY = 458756;
constexpr uint32_t TAG_JPEG_THUMBNAIL_QUALITY = 458757;
constexpr uint32_t TAG_JPEG_THUMBNAIL_SIZE = 458758;
constexpr uint32_t TAG_JPEG_AVAILABLE_THUMBNAIL_SIZES = 458759;
constexpr uint32_t TAG_JPEG_MAX_SIZE = 458760;
constexpr uint32_t TAG_LENS_FOCUS_DISTANCE = 524291;
constexpr uint32_t TAG_LENS_OPTICAL_STABILIZATION_MODE = 524292;
constexpr uint32_t TAG_LENS_FACING = 524293;
constexpr uint32_t TAG_LENS_STATE = 524297;
constexpr uint32_t TAG_LENS_INFO_AVAILABLE_APERTURES = 589824;
constexpr uint32_t TAG_LENS_INFO_AVAILABLE_FILTER_DENSITIES = 589825;
constexpr uint32_t TAG_LENS_INFO_AVAILABLE_FOCAL_LENGTHS = 589826;
constexpr uint32_t TAG_LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION = 589827;
constexpr uint32_t TAG_LENS_INFO_HYPERFOCAL_DISTANCE = 589828;
constexpr uint32_t TAG_LENS_INFO_MINIMUM_FOCUS_DISTANCE = 589829;
constexpr uint32_t TAG_LENS_INFO_FOCUS_DISTANCE_CALIBRATION = 589831;
constexpr uint32_t TAG_NOISE_REDUCTION_MODE = 655360;
constexpr uint32_t TAG_NOISE_REDUCTION_AVAILABLE_NOISE_REDUCTION_MODES = 655362;
constexpr uint32_t TAG_REQUEST_MAX_NUM_OUTPUT_STREAMS = 786438;
constexpr uint32_t TAG_REQUEST_MAX_NUM_INPUT_STREAMS = 786440;
constexpr uint32_t TAG_REQUEST_PIPELINE_DEPTH = 786441;
constexpr uint32_t TAG_REQUEST_PIPELINE_MAX_DEPTH = 786442;
constexpr uint32_t TAG_REQUEST_PARTIAL_RESULT_COUNT = 786443;
constexpr uint32_t TAG_REQUEST_AVAILABLE_CAPABILITIES = 786444;
constexpr uint32_t TAG_REQUEST_AVAILABLE_REQUEST_KEYS = 786445;
constexpr uint32_t TAG_REQUEST_AVAILABLE_RESULT_KEYS = 786446;
constexpr uint32_t TAG_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS = 786447;
constexpr uint32_t TAG_SCALER_CROP_REGION = 851968;
constexpr uint32_t TAG_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM = 851972;
constexpr uint32_t TAG_SCALER_AVAILABLE_STREAM_CONFIGURATIONS = 851978;
constexpr uint32_t TAG_SCALER_AVAILABLE_MIN_FRAME_DURATIONS = 851979;
constexpr uint32_t TAG_SCALER_AVAILABLE_STALL_DURATIONS = 851980;
constexpr uint32_t TAG_SCALER_CROPPING_TYPE = 851981;
constexpr uint32_t TAG_SENSOR_EXPOSURE_TIME = 917504;
constexpr uint32_t TAG_SENSOR_FRAME_DURATION = 917505;
constexpr uint32_t TAG_SENSOR_SENSITIVITY = 917506;
constexpr uint32_t TAG_SENSOR_ORIENTATION = 917518;
constexpr uint32_t TAG_SENSOR_TIMESTAMP = 917520;
constexpr uint32_t TAG_SENSOR_TEST_PATTERN_MODE = 917528;
constexpr uint32_t TAG_SENSOR_AVAILABLE_TEST_PATTERN_MODES = 917529;
constexpr uint32_t TAG_SENSOR_ROLLING_SHUTTER_SKEW = 917530;
constexpr uint32_t TAG_SENSOR_INFO_ACTIVE_ARRAY_SIZE = 983040;
constexpr uint32_t TAG_SENSOR_INFO_SENSITIVITY_RANGE = 983041;
constexpr uint32_t TAG_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT = 983042;
constexpr uint32_t TAG_SENSOR_INFO_EXPOSURE_TIME_RANGE = 983043;
constexpr uint32_t TAG_SENSOR_INFO_MAX_FRAME_DURATION = 983044;
constexpr uint32_t TAG_SENSOR_INFO_PHYSICAL_SIZE = 983045;
constexpr uint32_t TAG_SENSOR_INFO_PIXEL_ARRAY_SIZE = 983046;
constexpr uint32_t TAG_SENSOR_INFO_WHITE_LEVEL = 983047;
constexpr uint32_t TAG_SENSOR_INFO_TIMESTAMP_SOURCE = 983048;
constexpr uint32_t TAG_SENSOR_INFO_PRE_CORRECTION_ACTIVE_ARRAY_SIZE = 983050;
constexpr uint32_t TAG_STATISTICS_FACE_DETECT_MODE = 1114112;
constexpr uint32_t TAG_STATISTICS_HOT_PIXEL_MAP_MODE = 1114115;
constexpr uint32_t TAG_STATISTICS_LENS_SHADING_MAP_MODE = 1114128;
constexpr uint32_t TAG_STATISTICS_INFO_AVAILABLE_FACE_DETECT_MODES = 1179648;
constexpr uint32_t TAG_STATISTICS_INFO_MAX_FACE_COUNT = 1179650;
constexpr uint32_t TAG_TONEMAP_MODE = 1245187;
constexpr uint32_t TAG_TONEMAP_AVAILABLE_TONE_MAP_MODES = 1245189;
constexpr uint32_t TAG_INFO_SUPPORTED_HARDWARE_LEVEL = 1376256;
constexpr uint32_t TAG_BLACK_LEVEL_LOCK = 1441792;
constexpr uint32_t TAG_SYNC_MAX_LATENCY = 1507329;
constexpr uint32_t TAG_DISTORTION_CORRECTION_MODE = 1769472;
constexpr uint32_t TAG_DISTORTION_CORRECTION_AVAILABLE_MODES = 1769473;

// ---------------------------------------------------------------- camera_metadata_t

enum MetaType : uint8_t { T_BYTE = 0, T_INT32 = 1, T_FLOAT = 2, T_INT64 = 3, T_RATIONAL = 5 };

struct MetaEntry {
    uint32_t tag;
    uint32_t count;
    uint32_t data;
    uint8_t type;
    uint8_t reserved[3];
};
static_assert(sizeof(MetaEntry) == 16, "camera metadata entry is 16 bytes");

size_t elementSize(uint8_t type) {
    switch (type) {
        case T_INT32:
        case T_FLOAT:
            return 4;
        case T_INT64:
        case T_RATIONAL:
        case 4:  // double
            return 8;
        default:
            return 1;
    }
}

class Meta {
   public:
    void add(uint32_t tag, MetaType type, const void* bytes, size_t count) {
        const size_t payload = elementSize(type) * count;
        MetaEntry entry{};
        entry.tag = tag;
        entry.count = static_cast<uint32_t>(count);
        entry.type = static_cast<uint8_t>(type);
        if (payload <= 4) {
            std::memcpy(&entry.data, bytes, payload);
        } else {
            const size_t aligned = (payload + 7u) & ~size_t{7};
            entry.data = static_cast<uint32_t>(data_.size());
            data_.resize(data_.size() + aligned, 0);
            std::memcpy(data_.data() + entry.data, bytes, payload);
        }
        entries_.push_back(entry);
    }

    template <typename T>
    void add(uint32_t tag, MetaType type, const T& value) {
        add(tag, type, &value, 1);
    }

    void addi32s(uint32_t tag, const std::vector<int32_t>& values) {
        add(tag, T_INT32, values.data(), values.size());
    }

    std::vector<uint8_t> finish() {
        std::sort(entries_.begin(), entries_.end(),
                  [](const MetaEntry& a, const MetaEntry& b) { return a.tag < b.tag; });
        const uint32_t count = static_cast<uint32_t>(entries_.size());
        const uint32_t dataCount = static_cast<uint32_t>(data_.size());
        const uint32_t entriesStart = 48;
        const uint32_t dataStart = (entriesStart + count * 16u + 7u) & ~7u;
        const uint32_t size = (dataStart + dataCount + 7u) & ~7u;
        std::vector<uint8_t> out(size, 0);
        auto put = [&](uint32_t offset, uint32_t value) { std::memcpy(out.data() + offset, &value, 4); };
        put(0, size);
        put(4, 1);
        put(8, 1);
        put(12, count);
        put(16, count);
        put(20, entriesStart);
        put(24, dataCount);
        put(28, dataCount);
        put(32, dataStart);
        const uint64_t vendor = ~uint64_t{0};
        std::memcpy(out.data() + 40, &vendor, 8);
        std::memcpy(out.data() + entriesStart, entries_.data(), count * sizeof(MetaEntry));
        if (!data_.empty()) std::memcpy(out.data() + dataStart, data_.data(), data_.size());
        return out;
    }

    std::vector<int32_t> tags() const {
        std::vector<int32_t> out;
        out.reserve(entries_.size());
        for (const auto& entry : entries_) out.push_back(static_cast<int32_t>(entry.tag));
        return out;
    }

   private:
    std::vector<MetaEntry> entries_;
    std::vector<uint8_t> data_;
};

// Reads entries out of a serialized camera_metadata_t (the request settings).
class MetaReader {
   public:
    explicit MetaReader(const std::vector<uint8_t>& bytes) : bytes_(bytes) {}

    template <typename T>
    bool get(uint32_t tag, T* out) const {
        uint32_t size, count, entriesStart, dataStart;
        if (bytes_.size() < 48) return false;
        std::memcpy(&size, bytes_.data(), 4);
        std::memcpy(&count, bytes_.data() + 12, 4);
        std::memcpy(&entriesStart, bytes_.data() + 20, 4);
        std::memcpy(&dataStart, bytes_.data() + 32, 4);
        if (size > bytes_.size() || entriesStart + uint64_t{count} * 16 > size) return false;
        for (uint32_t i = 0; i < count; ++i) {
            MetaEntry entry;
            std::memcpy(&entry, bytes_.data() + entriesStart + i * 16u, sizeof(entry));
            if (entry.tag != tag || entry.count < 1) continue;
            const size_t element = elementSize(entry.type);
            if (element != sizeof(T)) return false;
            const size_t payload = element * entry.count;
            if (payload <= 4) {
                std::memcpy(out, &entry.data, sizeof(T));
            } else {
                const uint64_t at = uint64_t{dataStart} + entry.data;
                if (at + sizeof(T) > size) return false;
                std::memcpy(out, bytes_.data() + at, sizeof(T));
            }
            return true;
        }
        return false;
    }

   private:
    const std::vector<uint8_t>& bytes_;
};

struct Rational {
    int32_t numerator;
    int32_t denominator;
};

// What the HAL keeps from request settings (they are sticky: an empty settings buffer
// means "same as the previous request").
struct Settings {
    uint8_t captureIntent = 1;
    int32_t jpegOrientation = 0;
    uint8_t jpegQuality = 95;
    uint8_t aeMode = 1;
    uint8_t afMode = 0;
    uint8_t aePrecaptureTrigger = 0;
    uint8_t afTrigger = 0;
    int32_t fps[2] = {15, 30};

    void update(const std::vector<uint8_t>& bytes) {
        if (bytes.empty()) {
            aePrecaptureTrigger = 0;  // triggers are one-shot
            afTrigger = 0;
            return;
        }
        MetaReader reader(bytes);
        reader.get(TAG_CONTROL_CAPTURE_INTENT, &captureIntent);
        reader.get(TAG_JPEG_ORIENTATION, &jpegOrientation);
        reader.get(TAG_JPEG_QUALITY, &jpegQuality);
        reader.get(TAG_CONTROL_AE_MODE, &aeMode);
        reader.get(TAG_CONTROL_AF_MODE, &afMode);
        aePrecaptureTrigger = 0;
        afTrigger = 0;
        reader.get(TAG_CONTROL_AE_PRECAPTURE_TRIGGER, &aePrecaptureTrigger);
        reader.get(TAG_CONTROL_AF_TRIGGER, &afTrigger);
        if (jpegQuality < 1 || jpegQuality > 100) jpegQuality = 95;
    }
};

void addControls(Meta& meta, uint8_t intent, const int32_t fps[2]) {
    const uint8_t b0 = 0, b1 = 1, b3 = 3;
    meta.add(TAG_CONTROL_MODE, T_BYTE, b1);
    meta.add(TAG_CONTROL_AE_MODE, T_BYTE, b1);
    meta.add(TAG_CONTROL_AE_ANTIBANDING_MODE, T_BYTE, b3);
    meta.add(TAG_CONTROL_AE_EXPOSURE_COMPENSATION, T_INT32, int32_t{0});
    meta.add(TAG_CONTROL_AE_LOCK, T_BYTE, b0);
    meta.add(TAG_CONTROL_AE_TARGET_FPS_RANGE, T_INT32, fps, 2);
    meta.add(TAG_CONTROL_AE_PRECAPTURE_TRIGGER, T_BYTE, b0);
    meta.add(TAG_CONTROL_AF_MODE, T_BYTE, b0);
    meta.add(TAG_CONTROL_AF_TRIGGER, T_BYTE, b0);
    meta.add(TAG_CONTROL_AWB_MODE, T_BYTE, b1);
    meta.add(TAG_CONTROL_AWB_LOCK, T_BYTE, b0);
    meta.add(TAG_CONTROL_CAPTURE_INTENT, T_BYTE, intent);
    meta.add(TAG_CONTROL_EFFECT_MODE, T_BYTE, b0);
    meta.add(TAG_CONTROL_SCENE_MODE, T_BYTE, b0);
    meta.add(TAG_CONTROL_VIDEO_STABILIZATION_MODE, T_BYTE, b0);
    meta.add(TAG_FLASH_MODE, T_BYTE, b0);
    meta.add(TAG_LENS_OPTICAL_STABILIZATION_MODE, T_BYTE, b0);
    meta.add(TAG_LENS_FOCUS_DISTANCE, T_FLOAT, 0.f);
    const int32_t crop[] = {0, 0, kSensorW, kSensorH};
    meta.add(TAG_SCALER_CROP_REGION, T_INT32, crop, 4);
    meta.add(TAG_STATISTICS_FACE_DETECT_MODE, T_BYTE, b0);
    meta.add(TAG_NOISE_REDUCTION_MODE, T_BYTE, b0);
    meta.add(TAG_EDGE_MODE, T_BYTE, b0);
    meta.add(TAG_COLOR_CORRECTION_MODE, T_BYTE, b1);
    meta.add(TAG_COLOR_CORRECTION_ABERRATION_MODE, T_BYTE, b0);
    meta.add(TAG_HOT_PIXEL_MODE, T_BYTE, b0);
    meta.add(TAG_TONEMAP_MODE, T_BYTE, b1);
    meta.add(TAG_BLACK_LEVEL_LOCK, T_BYTE, b0);
    meta.add(TAG_SENSOR_TEST_PATTERN_MODE, T_INT32, int32_t{0});
    meta.add(TAG_DISTORTION_CORRECTION_MODE, T_BYTE, b0);
    meta.add(TAG_JPEG_QUALITY, T_BYTE, uint8_t{95});
    meta.add(TAG_JPEG_THUMBNAIL_QUALITY, T_BYTE, uint8_t{90});
    const int32_t thumb[] = {0, 0};
    meta.add(TAG_JPEG_THUMBNAIL_SIZE, T_INT32, thumb, 2);
    meta.add(TAG_JPEG_ORIENTATION, T_INT32, int32_t{0});
}

std::vector<uint8_t> requestTemplate(RequestTemplate type) {
    uint8_t intent = 1;
    int32_t fps[2] = {15, 30};
    switch (type) {
        case RequestTemplate::STILL_CAPTURE:
            intent = 2;
            break;
        case RequestTemplate::VIDEO_RECORD:
            intent = 3;
            fps[0] = 30;
            break;
        case RequestTemplate::VIDEO_SNAPSHOT:
            intent = 4;
            fps[0] = 30;
            break;
        default:
            break;
    }
    Meta meta;
    addControls(meta, intent, fps);
    return meta.finish();
}

std::vector<uint8_t> resultMetadata(int64_t timestamp, const Settings& s) {
    Meta meta;
    const uint8_t b0 = 0, b1 = 1, b3 = 3;
    meta.add(TAG_CONTROL_MODE, T_BYTE, b1);
    meta.add(TAG_CONTROL_AE_MODE, T_BYTE, s.aeMode);
    meta.add(TAG_CONTROL_AE_ANTIBANDING_MODE, T_BYTE, b3);
    meta.add(TAG_CONTROL_AE_EXPOSURE_COMPENSATION, T_INT32, int32_t{0});
    meta.add(TAG_CONTROL_AE_LOCK, T_BYTE, b0);
    meta.add(TAG_CONTROL_AE_TARGET_FPS_RANGE, T_INT32, s.fps, 2);
    meta.add(TAG_CONTROL_AE_PRECAPTURE_TRIGGER, T_BYTE, s.aePrecaptureTrigger);
    meta.add(TAG_CONTROL_AF_MODE, T_BYTE, s.afMode);
    meta.add(TAG_CONTROL_AF_TRIGGER, T_BYTE, s.afTrigger);
    meta.add(TAG_CONTROL_AWB_MODE, T_BYTE, b1);
    meta.add(TAG_CONTROL_AWB_LOCK, T_BYTE, b0);
    meta.add(TAG_CONTROL_CAPTURE_INTENT, T_BYTE, s.captureIntent);
    meta.add(TAG_CONTROL_EFFECT_MODE, T_BYTE, b0);
    meta.add(TAG_CONTROL_SCENE_MODE, T_BYTE, b0);
    meta.add(TAG_CONTROL_VIDEO_STABILIZATION_MODE, T_BYTE, b0);
    meta.add(TAG_FLASH_MODE, T_BYTE, b0);
    meta.add(TAG_LENS_OPTICAL_STABILIZATION_MODE, T_BYTE, b0);
    meta.add(TAG_LENS_FOCUS_DISTANCE, T_FLOAT, 0.f);
    const int32_t crop[] = {0, 0, kSensorW, kSensorH};
    meta.add(TAG_SCALER_CROP_REGION, T_INT32, crop, 4);
    meta.add(TAG_STATISTICS_FACE_DETECT_MODE, T_BYTE, b0);
    meta.add(TAG_NOISE_REDUCTION_MODE, T_BYTE, b0);
    meta.add(TAG_EDGE_MODE, T_BYTE, b0);
    meta.add(TAG_COLOR_CORRECTION_MODE, T_BYTE, b1);
    meta.add(TAG_COLOR_CORRECTION_ABERRATION_MODE, T_BYTE, b0);
    meta.add(TAG_HOT_PIXEL_MODE, T_BYTE, b0);
    meta.add(TAG_TONEMAP_MODE, T_BYTE, b1);
    meta.add(TAG_BLACK_LEVEL_LOCK, T_BYTE, b0);
    meta.add(TAG_SENSOR_TEST_PATTERN_MODE, T_INT32, int32_t{0});
    meta.add(TAG_DISTORTION_CORRECTION_MODE, T_BYTE, b0);
    meta.add(TAG_JPEG_QUALITY, T_BYTE, s.jpegQuality);
    meta.add(TAG_JPEG_THUMBNAIL_QUALITY, T_BYTE, uint8_t{90});
    const int32_t thumb[] = {0, 0};
    meta.add(TAG_JPEG_THUMBNAIL_SIZE, T_INT32, thumb, 2);
    meta.add(TAG_JPEG_ORIENTATION, T_INT32, s.jpegOrientation);
    meta.add(TAG_SENSOR_TIMESTAMP, T_INT64, timestamp);
    meta.add(TAG_SENSOR_EXPOSURE_TIME, T_INT64, int64_t{10000000});
    meta.add(TAG_SENSOR_FRAME_DURATION, T_INT64, kFrameNs);
    meta.add(TAG_SENSOR_SENSITIVITY, T_INT32, int32_t{100});
    meta.add(TAG_SENSOR_ROLLING_SHUTTER_SKEW, T_INT64, int64_t{0});
    const uint8_t aeConverged = 2, afInactive = 0, awbConverged = 2, flashUnavailable = 0;
    meta.add(TAG_CONTROL_AE_STATE, T_BYTE, aeConverged);
    meta.add(TAG_CONTROL_AF_STATE, T_BYTE, afInactive);
    meta.add(TAG_CONTROL_AWB_STATE, T_BYTE, awbConverged);
    meta.add(TAG_FLASH_STATE, T_BYTE, flashUnavailable);
    meta.add(TAG_LENS_STATE, T_BYTE, b0);
    meta.add(TAG_REQUEST_PIPELINE_DEPTH, T_BYTE, uint8_t{2});
    meta.add(TAG_STATISTICS_HOT_PIXEL_MAP_MODE, T_BYTE, b0);
    meta.add(TAG_STATISTICS_LENS_SHADING_MAP_MODE, T_BYTE, b0);
    return meta.finish();
}

const int32_t kSizes[][2] = {{1920, 1440}, {1920, 1080}, {1280, 960}, {1280, 720}, {640, 480}, {320, 240}};

std::vector<uint8_t> staticCharacteristics(bool front) {
    Meta meta;
    const uint8_t zero = 0, one = 1;
    const uint8_t aberration[] = {0};
    meta.add(TAG_COLOR_CORRECTION_AVAILABLE_ABERRATION_MODES, T_BYTE, aberration, 1);
    const uint8_t antibanding[] = {3, 0};
    meta.add(TAG_CONTROL_AE_AVAILABLE_ANTIBANDING_MODES, T_BYTE, antibanding, 2);
    const uint8_t aeModes[] = {1};
    meta.add(TAG_CONTROL_AE_AVAILABLE_MODES, T_BYTE, aeModes, 1);
    const int32_t fps[] = {15, 30, 30, 30};
    meta.add(TAG_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, T_INT32, fps, 4);
    const int32_t aeRange[] = {0, 0};
    meta.add(TAG_CONTROL_AE_COMPENSATION_RANGE, T_INT32, aeRange, 2);
    const Rational step{1, 1};
    meta.add(TAG_CONTROL_AE_COMPENSATION_STEP, T_RATIONAL, step);
    const uint8_t afModes[] = {0};
    meta.add(TAG_CONTROL_AF_AVAILABLE_MODES, T_BYTE, afModes, 1);
    const uint8_t effects[] = {0};
    meta.add(TAG_CONTROL_AVAILABLE_EFFECTS, T_BYTE, effects, 1);
    const uint8_t scenes[] = {0};
    meta.add(TAG_CONTROL_AVAILABLE_SCENE_MODES, T_BYTE, scenes, 1);
    const uint8_t stab[] = {0};
    meta.add(TAG_CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES, T_BYTE, stab, 1);
    const uint8_t awb[] = {1};
    meta.add(TAG_CONTROL_AWB_AVAILABLE_MODES, T_BYTE, awb, 1);
    const int32_t regions[] = {0, 0, 0};
    meta.add(TAG_CONTROL_MAX_REGIONS, T_INT32, regions, 3);
    meta.add(TAG_CONTROL_AE_LOCK_AVAILABLE, T_BYTE, zero);
    meta.add(TAG_CONTROL_AWB_LOCK_AVAILABLE, T_BYTE, zero);
    const uint8_t modes[] = {1};
    meta.add(TAG_CONTROL_AVAILABLE_MODES, T_BYTE, modes, 1);
    const uint8_t edges[] = {0};
    meta.add(TAG_EDGE_AVAILABLE_EDGE_MODES, T_BYTE, edges, 1);
    meta.add(TAG_FLASH_INFO_AVAILABLE, T_BYTE, zero);
    const uint8_t hot[] = {0};
    meta.add(TAG_HOT_PIXEL_AVAILABLE_HOT_PIXEL_MODES, T_BYTE, hot, 1);
    const int32_t thumbs[] = {0, 0};
    meta.add(TAG_JPEG_AVAILABLE_THUMBNAIL_SIZES, T_INT32, thumbs, 2);
    meta.add(TAG_JPEG_MAX_SIZE, T_INT32, kJpegMaxSize);
    meta.add(TAG_LENS_FACING, T_BYTE, front ? zero : one);
    const float aperture[] = {2.0f};
    meta.add(TAG_LENS_INFO_AVAILABLE_APERTURES, T_FLOAT, aperture, 1);
    const float density[] = {0.f};
    meta.add(TAG_LENS_INFO_AVAILABLE_FILTER_DENSITIES, T_FLOAT, density, 1);
    const float focal[] = {3.5f};
    meta.add(TAG_LENS_INFO_AVAILABLE_FOCAL_LENGTHS, T_FLOAT, focal, 1);
    meta.add(TAG_LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION, T_BYTE, zero);
    meta.add(TAG_LENS_INFO_HYPERFOCAL_DISTANCE, T_FLOAT, 0.f);
    meta.add(TAG_LENS_INFO_MINIMUM_FOCUS_DISTANCE, T_FLOAT, 0.f);  // fixed focus
    meta.add(TAG_LENS_INFO_FOCUS_DISTANCE_CALIBRATION, T_BYTE, zero);
    meta.add(TAG_NOISE_REDUCTION_AVAILABLE_NOISE_REDUCTION_MODES, T_BYTE, zero);
    meta.add(TAG_REQUEST_AVAILABLE_CAPABILITIES, T_BYTE, zero);  // BACKWARD_COMPATIBLE
    const int32_t outputs[] = {0, kMaxProcessedStreams, kMaxStallingStreams};
    meta.add(TAG_REQUEST_MAX_NUM_OUTPUT_STREAMS, T_INT32, outputs, 3);
    meta.add(TAG_REQUEST_MAX_NUM_INPUT_STREAMS, T_INT32, int32_t{0});
    meta.add(TAG_REQUEST_PARTIAL_RESULT_COUNT, T_INT32, int32_t{1});
    meta.add(TAG_REQUEST_PIPELINE_MAX_DEPTH, T_BYTE, uint8_t{4});
    meta.add(TAG_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, T_FLOAT, 1.f);

    const int32_t formats[] = {static_cast<int32_t>(PixelFormat::IMPLEMENTATION_DEFINED),
                               static_cast<int32_t>(PixelFormat::YCBCR_420_888),
                               static_cast<int32_t>(PixelFormat::RGBA_8888),
                               static_cast<int32_t>(PixelFormat::BLOB)};
    std::vector<int32_t> configs;
    std::vector<int64_t> durations;
    std::vector<int64_t> stalls;
    for (int format : formats) {
        const bool jpeg = format == static_cast<int32_t>(PixelFormat::BLOB);
        for (const auto& size : kSizes) {
            configs.insert(configs.end(), {format, size[0], size[1], 0 /* OUTPUT */});
            durations.insert(durations.end(), {format, size[0], size[1], kFrameNs});
            stalls.insert(stalls.end(), {format, size[0], size[1], jpeg ? kJpegStallNs : 0});
        }
    }
    meta.addi32s(TAG_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, configs);
    meta.add(TAG_SCALER_AVAILABLE_MIN_FRAME_DURATIONS, T_INT64, durations.data(), durations.size());
    meta.add(TAG_SCALER_AVAILABLE_STALL_DURATIONS, T_INT64, stalls.data(), stalls.size());
    meta.add(TAG_SCALER_CROPPING_TYPE, T_BYTE, zero);
    const int32_t active[] = {0, 0, kSensorW, kSensorH};
    meta.add(TAG_SENSOR_INFO_ACTIVE_ARRAY_SIZE, T_INT32, active, 4);
    meta.add(TAG_SENSOR_INFO_PRE_CORRECTION_ACTIVE_ARRAY_SIZE, T_INT32, active, 4);
    const int32_t pixels[] = {kSensorW, kSensorH};
    meta.add(TAG_SENSOR_INFO_PIXEL_ARRAY_SIZE, T_INT32, pixels, 2);
    const int32_t iso[] = {50, 800};
    meta.add(TAG_SENSOR_INFO_SENSITIVITY_RANGE, T_INT32, iso, 2);
    meta.add(TAG_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT, T_BYTE, zero);
    const int64_t exposure[] = {1000000, 100000000};
    meta.add(TAG_SENSOR_INFO_EXPOSURE_TIME_RANGE, T_INT64, exposure, 2);
    meta.add(TAG_SENSOR_INFO_MAX_FRAME_DURATION, T_INT64, int64_t{200000000});
    const float physical[] = {4.8f, 3.6f};
    meta.add(TAG_SENSOR_INFO_PHYSICAL_SIZE, T_FLOAT, physical, 2);
    meta.add(TAG_SENSOR_INFO_WHITE_LEVEL, T_INT32, int32_t{1023});
    meta.add(TAG_SENSOR_INFO_TIMESTAMP_SOURCE, T_BYTE, zero);
    meta.add(TAG_SENSOR_ORIENTATION, T_INT32, int32_t{front ? 270 : 90});
    meta.add(TAG_SENSOR_AVAILABLE_TEST_PATTERN_MODES, T_INT32, int32_t{0});
    meta.add(TAG_STATISTICS_INFO_AVAILABLE_FACE_DETECT_MODES, T_BYTE, zero);
    meta.add(TAG_STATISTICS_INFO_MAX_FACE_COUNT, T_INT32, int32_t{0});
    meta.add(TAG_TONEMAP_AVAILABLE_TONE_MAP_MODES, T_BYTE, one);
    meta.add(TAG_INFO_SUPPORTED_HARDWARE_LEVEL, T_BYTE, zero);  // LIMITED
    meta.add(TAG_SYNC_MAX_LATENCY, T_INT32, int32_t{0});
    meta.add(TAG_DISTORTION_CORRECTION_AVAILABLE_MODES, T_BYTE, zero);

    std::vector<int32_t> requestKeys = {
            TAG_CONTROL_MODE,
            TAG_CONTROL_AE_MODE,
            TAG_CONTROL_AE_ANTIBANDING_MODE,
            TAG_CONTROL_AE_EXPOSURE_COMPENSATION,
            TAG_CONTROL_AE_LOCK,
            TAG_CONTROL_AE_TARGET_FPS_RANGE,
            TAG_CONTROL_AE_PRECAPTURE_TRIGGER,
            TAG_CONTROL_AF_MODE,
            TAG_CONTROL_AF_TRIGGER,
            TAG_CONTROL_AWB_MODE,
            TAG_CONTROL_AWB_LOCK,
            TAG_CONTROL_CAPTURE_INTENT,
            TAG_CONTROL_EFFECT_MODE,
            TAG_CONTROL_SCENE_MODE,
            TAG_CONTROL_VIDEO_STABILIZATION_MODE,
            TAG_FLASH_MODE,
            TAG_LENS_OPTICAL_STABILIZATION_MODE,
            TAG_LENS_FOCUS_DISTANCE,
            TAG_SCALER_CROP_REGION,
            TAG_STATISTICS_FACE_DETECT_MODE,
            TAG_NOISE_REDUCTION_MODE,
            TAG_EDGE_MODE,
            TAG_COLOR_CORRECTION_MODE,
            TAG_COLOR_CORRECTION_ABERRATION_MODE,
            TAG_HOT_PIXEL_MODE,
            TAG_TONEMAP_MODE,
            TAG_BLACK_LEVEL_LOCK,
            TAG_SENSOR_TEST_PATTERN_MODE,
            TAG_DISTORTION_CORRECTION_MODE,
            TAG_JPEG_QUALITY,
            TAG_JPEG_THUMBNAIL_QUALITY,
            TAG_JPEG_THUMBNAIL_SIZE,
            TAG_JPEG_ORIENTATION,
    };
    std::vector<int32_t> resultKeys = requestKeys;
    const uint32_t extra[] = {TAG_SENSOR_TIMESTAMP,           TAG_SENSOR_EXPOSURE_TIME,
                              TAG_SENSOR_FRAME_DURATION,      TAG_SENSOR_SENSITIVITY,
                              TAG_SENSOR_ROLLING_SHUTTER_SKEW, TAG_CONTROL_AE_STATE,
                              TAG_CONTROL_AF_STATE,           TAG_CONTROL_AWB_STATE,
                              TAG_FLASH_STATE,                TAG_LENS_STATE,
                              TAG_REQUEST_PIPELINE_DEPTH,     TAG_STATISTICS_HOT_PIXEL_MAP_MODE,
                              TAG_STATISTICS_LENS_SHADING_MAP_MODE};
    for (uint32_t tag : extra) resultKeys.push_back(static_cast<int32_t>(tag));
    meta.addi32s(TAG_REQUEST_AVAILABLE_REQUEST_KEYS, requestKeys);
    meta.addi32s(TAG_REQUEST_AVAILABLE_RESULT_KEYS, resultKeys);
    auto characteristics = meta.tags();
    characteristics.push_back(static_cast<int32_t>(TAG_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS));
    std::sort(characteristics.begin(), characteristics.end());
    meta.addi32s(TAG_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS, characteristics);
    return meta.finish();
}

CameraMetadata blob(const std::vector<uint8_t>& bytes) {
    CameraMetadata metadata;
    metadata.metadata = bytes;
    return metadata;
}

// ---------------------------------------------------------------- the picture

struct Rgb {
    uint8_t r, g, b;
};

struct Yuv {
    uint8_t y, u, v;
};

Yuv toYuv(Rgb c) {  // BT.601 full range (JFIF)
    const float r = c.r, g = c.g, b = c.b;
    auto clamp = [](float v) { return static_cast<uint8_t>(std::min(255.f, std::max(0.f, v + 0.5f))); };
    return {clamp(0.299f * r + 0.587f * g + 0.114f * b),
            clamp(128.f - 0.168736f * r - 0.331264f * g + 0.5f * b),
            clamp(128.f + 0.5f * r - 0.418688f * g - 0.081312f * b)};
}

// Three colors: background, face, bar. Drawn in sensor coordinates (landscape); apps
// rotate by the sensor orientation, so the oval is wide here and tall on a phone screen.
class Pattern {
   public:
    Pattern(int width, int height, int frame, bool front) : w_(width), h_(height) {
        palette_[0] = front ? Rgb{0x26, 0x2a, 0x36} : Rgb{0x20, 0x20, 0x20};
        palette_[1] = Rgb{0xC0, 0x90, 0x70};
        palette_[2] = front ? Rgb{0x40, 0x80, 0xE0} : Rgb{0x40, 0xC0, 0x40};
        for (int i = 0; i < 3; ++i) yuv_[i] = toYuv(palette_[i]);
        rx_ = 0.30f * h_;  // along the sensor's long side: the face's height on screen
        ry_ = 0.22f * h_;
        const int bar = (frame * 9) % std::max(w_, 1);
        const int half = std::max(2, w_ / 150);
        bar0_ = std::max(0, bar - half);
        bar1_ = std::min(w_, bar + half);
    }

    int width() const { return w_; }

    // Palette index (0 background, 1 face, 2 bar) of each pixel in row y; out has width() bytes.
    void row(int y, uint8_t* out) const {
        std::memset(out, 0, static_cast<size_t>(w_));
        const float dy = (y + 0.5f - h_ / 2.f) / ry_;
        if (dy * dy < 1.f) {
            const float half = rx_ * std::sqrt(1.f - dy * dy);
            const int x0 = std::max(0, static_cast<int>(std::lround(w_ / 2.f - half)));
            const int x1 = std::min(w_, static_cast<int>(std::lround(w_ / 2.f + half)));
            if (x1 > x0) std::memset(out + x0, 1, static_cast<size_t>(x1 - x0));
        }
        if (bar1_ > bar0_) std::memset(out + bar0_, 2, static_cast<size_t>(bar1_ - bar0_));
    }

    Rgb rgb(int index) const { return palette_[index]; }
    Yuv yuv(int index) const { return yuv_[index]; }

   private:
    int w_, h_;
    float rx_, ry_;
    int bar0_, bar1_;
    Rgb palette_[3];
    Yuv yuv_[3];
};

// ---------------------------------------------------------------- baseline JPEG

class JpegEncoder {
   public:
    // 4:4:4 baseline JPEG with an EXIF orientation tag.
    std::vector<uint8_t> encode(const Pattern& pattern, int width, int height, int quality,
                                int orientationDegrees) {
        out_.clear();
        out_.reserve(static_cast<size_t>(width) * height / 4 + 4096);
        bits_ = 0;
        nbits_ = 0;
        buildTables(quality);
        marker(0xD8);
        writeExif(orientationDegrees);
        writeQuant();
        writeFrame(width, height);
        writeHuffman();
        writeScan();

        int prevDc[3] = {0, 0, 0};
        float block[3][64];
        std::vector<uint8_t> stripe(static_cast<size_t>(width) * 8);
        for (int by = 0; by < height; by += 8) {
            for (int y = 0; y < 8; ++y) {
                pattern.row(std::min(by + y, height - 1), stripe.data() + static_cast<size_t>(y) * width);
            }
            for (int bx = 0; bx < width; bx += 8) {
                for (int y = 0; y < 8; ++y) {
                    const uint8_t* line = stripe.data() + static_cast<size_t>(y) * width;
                    for (int x = 0; x < 8; ++x) {
                        const Yuv c = pattern.yuv(line[std::min(bx + x, width - 1)]);
                        block[0][y * 8 + x] = c.y - 128.f;
                        block[1][y * 8 + x] = c.u - 128.f;
                        block[2][y * 8 + x] = c.v - 128.f;
                    }
                }
                encodeBlock(block[0], quantY_, dcY_, acY_, &prevDc[0]);
                encodeBlock(block[1], quantC_, dcC_, acC_, &prevDc[1]);
                encodeBlock(block[2], quantC_, dcC_, acC_, &prevDc[2]);
            }
        }
        flushBits();
        marker(0xD9);
        return std::move(out_);
    }

   private:
    struct Huff {
        uint16_t code[256];
        uint8_t len[256];
    };

    static constexpr uint8_t kZigzag[64] = {
            0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
            41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
            30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
    static constexpr uint8_t kLumaQ[64] = {
            16, 11, 10, 16, 24,  40,  51,  61,  12, 12, 14, 19, 26,  58,  60,  55,
            14, 13, 16, 24, 40,  57,  69,  56,  14, 17, 22, 29, 51,  87,  80,  62,
            18, 22, 37, 56, 68,  109, 103, 77,  24, 35, 55, 64, 81,  104, 113, 92,
            49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99};
    static constexpr uint8_t kChromaQ[64] = {
            17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99, 24, 26, 56, 99, 99, 99,
            99, 99, 47, 66, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
            99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99};
    static constexpr uint8_t kDcYBits[16] = {0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
    static constexpr uint8_t kDcCBits[16] = {0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0};
    static constexpr uint8_t kDcVals[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    static constexpr uint8_t kAcYBits[16] = {0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d};
    static constexpr uint8_t kAcYVals[162] = {
            0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51,
            0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1,
            0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17, 0x18,
            0x19, 0x1a, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39,
            0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57,
            0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75,
            0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92,
            0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7,
            0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3,
            0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8,
            0xd9, 0xda, 0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2,
            0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa};
    static constexpr uint8_t kAcCBits[16] = {0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77};
    static constexpr uint8_t kAcCVals[162] = {
            0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07,
            0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09,
            0x23, 0x33, 0x52, 0xf0, 0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25,
            0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38,
            0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56,
            0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74,
            0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
            0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5,
            0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba,
            0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6,
            0xd7, 0xd8, 0xd9, 0xda, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2,
            0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa};

    static void buildHuff(const uint8_t bits[16], const uint8_t* vals, Huff* h) {
        std::memset(h, 0, sizeof(*h));
        uint16_t code = 0;
        int k = 0;
        for (int len = 1; len <= 16; ++len) {
            for (int i = 0; i < bits[len - 1]; ++i) {
                h->code[vals[k]] = code++;
                h->len[vals[k]] = static_cast<uint8_t>(len);
                ++k;
            }
            code <<= 1;
        }
    }

    void buildTables(int quality) {
        quality = std::min(100, std::max(1, quality));
        const int scale = quality < 50 ? 5000 / quality : 200 - quality * 2;
        for (int i = 0; i < 64; ++i) {
            quantY_[i] = static_cast<uint8_t>(std::min(255, std::max(1, (kLumaQ[i] * scale + 50) / 100)));
            quantC_[i] = static_cast<uint8_t>(std::min(255, std::max(1, (kChromaQ[i] * scale + 50) / 100)));
        }
        buildHuff(kDcYBits, kDcVals, &dcY_);
        buildHuff(kDcCBits, kDcVals, &dcC_);
        buildHuff(kAcYBits, kAcYVals, &acY_);
        buildHuff(kAcCBits, kAcCVals, &acC_);
        if (!cosReady_) {
            for (int u = 0; u < 8; ++u) {
                const float cu = u == 0 ? std::sqrt(0.125f) : 0.5f;
                for (int x = 0; x < 8; ++x) cos_[u][x] = cu * std::cos((2 * x + 1) * u * 3.14159265f / 16.f);
            }
            cosReady_ = true;
        }
    }

    void byte(uint8_t b) { out_.push_back(b); }
    void word(uint16_t w) {
        byte(static_cast<uint8_t>(w >> 8));
        byte(static_cast<uint8_t>(w));
    }
    void marker(uint8_t m) {
        byte(0xFF);
        byte(m);
    }

    void writeExif(int degrees) {
        uint16_t orientation = 1;
        switch (((degrees % 360) + 360) % 360) {
            case 90: orientation = 6; break;
            case 180: orientation = 3; break;
            case 270: orientation = 8; break;
            default: break;
        }
        marker(0xE1);
        word(2 + 6 + 8 + 2 + 12 + 4);
        const uint8_t header[] = {'E', 'x', 'i', 'f', 0, 0, 'M', 'M', 0, 42, 0, 0, 0, 8};
        for (uint8_t b : header) byte(b);
        word(1);       // one IFD0 entry
        word(0x0112);  // Orientation
        word(3);       // SHORT
        word(0);
        word(1);  // count
        word(orientation);
        word(0);
        word(0);  // no next IFD
        word(0);
    }

    void writeQuant() {
        marker(0xDB);
        word(2 + 2 * 65);
        byte(0);
        for (int i = 0; i < 64; ++i) byte(quantY_[kZigzag[i]]);
        byte(1);
        for (int i = 0; i < 64; ++i) byte(quantC_[kZigzag[i]]);
    }

    void writeFrame(int width, int height) {
        marker(0xC0);
        word(8 + 3 * 3);
        byte(8);
        word(static_cast<uint16_t>(height));
        word(static_cast<uint16_t>(width));
        byte(3);
        const uint8_t comps[3][3] = {{1, 0x11, 0}, {2, 0x11, 1}, {3, 0x11, 1}};
        for (const auto& c : comps) {
            byte(c[0]);
            byte(c[1]);
            byte(c[2]);
        }
    }

    void writeTable(uint8_t cls, const uint8_t bits[16], const uint8_t* vals, int count) {
        byte(cls);
        for (int i = 0; i < 16; ++i) byte(bits[i]);
        for (int i = 0; i < count; ++i) byte(vals[i]);
    }

    void writeHuffman() {
        marker(0xC4);
        word(2 + (17 + 12) * 2 + (17 + 162) * 2);
        writeTable(0x00, kDcYBits, kDcVals, 12);
        writeTable(0x10, kAcYBits, kAcYVals, 162);
        writeTable(0x01, kDcCBits, kDcVals, 12);
        writeTable(0x11, kAcCBits, kAcCVals, 162);
    }

    void writeScan() {
        marker(0xDA);
        word(6 + 2 * 3);
        byte(3);
        byte(1);
        byte(0x00);
        byte(2);
        byte(0x11);
        byte(3);
        byte(0x11);
        byte(0);
        byte(63);
        byte(0);
    }

    void putBits(uint32_t value, int count) {
        bits_ = (bits_ << count) | (value & ((1u << count) - 1));
        nbits_ += count;
        while (nbits_ >= 8) {
            const uint8_t b = static_cast<uint8_t>(bits_ >> (nbits_ - 8));
            byte(b);
            if (b == 0xFF) byte(0);
            nbits_ -= 8;
        }
    }

    void flushBits() {
        if (nbits_ > 0) putBits(0x7F, 8 - nbits_);
    }

    static int category(int v) {
        v = std::abs(v);
        int n = 0;
        while (v) {
            ++n;
            v >>= 1;
        }
        return n;
    }

    void putValue(int v, int n) {
        if (n == 0) return;
        if (v < 0) v += (1 << n) - 1;
        putBits(static_cast<uint32_t>(v), n);
    }

    void encodeBlock(const float* in, const uint8_t* quant, const Huff& dc, const Huff& ac, int* prevDc) {
        float tmp[64];
        for (int y = 0; y < 8; ++y) {  // rows
            for (int u = 0; u < 8; ++u) {
                float s = 0;
                for (int x = 0; x < 8; ++x) s += cos_[u][x] * in[y * 8 + x];
                tmp[y * 8 + u] = s;
            }
        }
        int coef[64];
        for (int u = 0; u < 8; ++u) {  // columns
            for (int v = 0; v < 8; ++v) {
                float s = 0;
                for (int y = 0; y < 8; ++y) s += cos_[v][y] * tmp[y * 8 + u];
                const int natural = v * 8 + u;
                coef[natural] = static_cast<int>(std::lround(s / quant[natural]));
            }
        }
        const int diff = coef[0] - *prevDc;
        *prevDc = coef[0];
        const int dcCat = category(diff);
        putBits(dc.code[dcCat], dc.len[dcCat]);
        putValue(diff, dcCat);
        int run = 0;
        for (int i = 1; i < 64; ++i) {
            const int v = coef[kZigzag[i]];
            if (v == 0) {
                ++run;
                continue;
            }
            while (run > 15) {
                putBits(ac.code[0xF0], ac.len[0xF0]);
                run -= 16;
            }
            const int cat = category(v);
            const int symbol = (run << 4) | cat;
            putBits(ac.code[symbol], ac.len[symbol]);
            putValue(v, cat);
            run = 0;
        }
        if (run > 0) putBits(ac.code[0x00], ac.len[0x00]);
    }

    std::vector<uint8_t> out_;
    uint32_t bits_ = 0;
    int nbits_ = 0;
    uint8_t quantY_[64], quantC_[64];
    Huff dcY_, dcC_, acY_, acC_;
    float cos_[8][8];
    bool cosReady_ = false;
};

constexpr uint8_t JpegEncoder::kZigzag[64];
constexpr uint8_t JpegEncoder::kLumaQ[64];
constexpr uint8_t JpegEncoder::kChromaQ[64];
constexpr uint8_t JpegEncoder::kDcYBits[16];
constexpr uint8_t JpegEncoder::kDcCBits[16];
constexpr uint8_t JpegEncoder::kDcVals[12];
constexpr uint8_t JpegEncoder::kAcYBits[16];
constexpr uint8_t JpegEncoder::kAcYVals[162];
constexpr uint8_t JpegEncoder::kAcCBits[16];
constexpr uint8_t JpegEncoder::kAcCVals[162];

// ---------------------------------------------------------------- buffers

enum class Kind { Rgba, Yuv, Blob };

Kind kindOf(PixelFormat format) {
    if (format == PixelFormat::YCBCR_420_888) return Kind::Yuv;
    if (format == PixelFormat::BLOB) return Kind::Blob;
    return Kind::Rgba;
}

bool supportedFormat(PixelFormat format) {
    return format == PixelFormat::IMPLEMENTATION_DEFINED || format == PixelFormat::RGBA_8888 ||
           format == PixelFormat::YCBCR_420_888 || format == PixelFormat::BLOB;
}

bool supportedSize(int32_t width, int32_t height) {
    for (const auto& size : kSizes) {
        if (size[0] == width && size[1] == height) return true;
    }
    return false;
}

bool supportedCombination(const std::vector<Stream>& streams) {
    int processed = 0, stalling = 0;
    for (const auto& stream : streams) {
        if (stream.streamType != StreamType::OUTPUT || !supportedFormat(stream.format)) return false;
        if (!supportedSize(stream.width, stream.height)) return false;
        if (stream.format == PixelFormat::BLOB) {
            ++stalling;
        } else {
            ++processed;
        }
    }
    return processed <= kMaxProcessedStreams && stalling <= kMaxStallingStreams;
}

struct DcHandle {
    int version;
    int numFds;
    int numInts;
    int data[];
};

using CreateFromHandleFn = int (*)(const AHardwareBuffer_Desc*, const DcHandle*, int32_t, AHardwareBuffer**);

CreateFromHandleFn createFromHandle() {
    static CreateFromHandleFn fn = nullptr;
    static bool tried = false;
    if (!tried) {
        tried = true;
        void* lib = dlopen("libnativewindow.so", RTLD_NOW);
        if (lib == nullptr) {
            ALOGE("dlopen libnativewindow: %s", dlerror());
        } else {
            fn = reinterpret_cast<CreateFromHandleFn>(dlsym(lib, "AHardwareBuffer_createFromHandle"));
            if (fn == nullptr) ALOGE("AHardwareBuffer_createFromHandle missing: %s", dlerror());
        }
    }
    return fn;
}

struct StreamInfo {
    int32_t width = 0;
    int32_t height = 0;
    Kind kind = Kind::Rgba;
    int64_t bufferSize = 0;
};

struct CachedBuffer {
    AHardwareBuffer* hardware = nullptr;  // RGBA streams
    uint8_t* map = nullptr;               // YUV and BLOB streams
    size_t mapSize = 0;
    std::vector<int> fds;
    std::vector<int32_t> ints;
};

struct PendingBuffer {
    int32_t streamId = 0;
    int64_t bufferId = 0;
    CachedBuffer* cached = nullptr;
    int fence = -1;
};

struct Pending {
    int32_t frameNumber = 0;
    Settings settings;
    std::vector<PendingBuffer> buffers;
};

int64_t bootTime() {
    timespec now{};
    clock_gettime(CLOCK_BOOTTIME, &now);
    return static_cast<int64_t>(now.tv_sec) * 1000000000LL + now.tv_nsec;
}

class Session : public BnCameraDeviceSession {
   public:
    Session(const std::shared_ptr<ICameraDeviceCallback>& callback, bool front)
        : callback_(callback), front_(front) {
        worker_ = std::thread([this] { loop(); });
    }

    ~Session() override { shutdown(); }

    ScopedAStatus close() override {
        shutdown();
        return ScopedAStatus::ok();
    }

    ScopedAStatus configureStreams(const StreamConfiguration& requested, std::vector<HalStream>* aidlReturn) override {
        return configure(requested, aidlReturn);
    }

    ScopedAStatus configureStreamsV2(const StreamConfiguration& requested, ConfigureStreamsRet* aidlReturn) override {
        return configure(requested, &aidlReturn->halStreams);
    }

    ScopedAStatus constructDefaultRequestSettings(RequestTemplate type, CameraMetadata* aidlReturn) override {
        if (type == RequestTemplate::ZERO_SHUTTER_LAG || type == RequestTemplate::MANUAL) {
            return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        *aidlReturn = blob(requestTemplate(type));
        return ScopedAStatus::ok();
    }

    ScopedAStatus flush() override {
        std::unique_lock<std::mutex> lock(mu_);
        flushing_ = true;
        cv_.notify_all();
        idle_.wait(lock, [this] { return queue_.empty() && !busy_; });
        flushing_ = false;
        return ScopedAStatus::ok();
    }

    ScopedAStatus getCaptureRequestMetadataQueue(MQDescriptor<int8_t, SynchronizedReadWrite>* aidlReturn) override {
        *aidlReturn = MQDescriptor<int8_t, SynchronizedReadWrite>{};
        aidlReturn->quantum = 1;
        return ScopedAStatus::ok();
    }

    ScopedAStatus getCaptureResultMetadataQueue(MQDescriptor<int8_t, SynchronizedReadWrite>* aidlReturn) override {
        *aidlReturn = MQDescriptor<int8_t, SynchronizedReadWrite>{};
        aidlReturn->quantum = 1;
        return ScopedAStatus::ok();
    }

    ScopedAStatus isReconfigurationRequired(const CameraMetadata&, const CameraMetadata&, bool* aidlReturn) override {
        *aidlReturn = false;
        return ScopedAStatus::ok();
    }

    ScopedAStatus processCaptureRequest(const std::vector<CaptureRequest>& requests,
                                        const std::vector<BufferCache>& cachesToRemove,
                                        int32_t* aidlReturn) override {
        dropCaches(cachesToRemove);
        std::vector<Pending> pending;
        for (const auto& request : requests) {
            settings_.update(request.settings.metadata);
            Pending item;
            item.frameNumber = request.frameNumber;
            item.settings = settings_;
            for (const auto& output : request.outputBuffers) {
                PendingBuffer buffer;
                buffer.streamId = output.streamId;
                buffer.bufferId = output.bufferId;
                buffer.cached = lookup(output);
                if (!output.acquireFence.fds.empty() && output.acquireFence.fds[0].get() >= 0) {
                    buffer.fence = ::dup(output.acquireFence.fds[0].get());
                }
                item.buffers.push_back(buffer);
            }
            pending.push_back(std::move(item));
        }
        {
            std::lock_guard<std::mutex> lock(mu_);
            for (auto& item : pending) queue_.push_back(std::move(item));
        }
        cv_.notify_one();
        *aidlReturn = static_cast<int32_t>(requests.size());
        return ScopedAStatus::ok();
    }

    ScopedAStatus signalStreamFlush(const std::vector<int32_t>&, int32_t) override { return ScopedAStatus::ok(); }

    ScopedAStatus switchToOffline(const std::vector<int32_t>&, CameraOfflineSessionInfo*,
                                  std::shared_ptr<ICameraOfflineSession>*) override {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus repeatingRequestEnd(int32_t, const std::vector<int32_t>&) override { return ScopedAStatus::ok(); }

   private:
    ScopedAStatus configure(const StreamConfiguration& requested, std::vector<HalStream>* out) {
        if (!supportedCombination(requested.streams)) {
            for (const auto& stream : requested.streams) {
                ALOGE("rejected stream %d format %d %dx%d type %d", stream.id, static_cast<int>(stream.format),
                      stream.width, stream.height, static_cast<int>(stream.streamType));
            }
            return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        {
            // let queued frames finish before their streams go away
            std::unique_lock<std::mutex> lock(mu_);
            flushing_ = true;
            cv_.notify_all();
            idle_.wait(lock, [this] { return queue_.empty() && !busy_; });
            flushing_ = false;
            releaseAllLocked();
            streams_.clear();
        }
        out->clear();
        std::lock_guard<std::mutex> lock(mu_);
        for (const auto& stream : requested.streams) {
            StreamInfo info;
            info.width = stream.width;
            info.height = stream.height;
            info.kind = kindOf(stream.format);
            info.bufferSize = stream.bufferSize;
            streams_[stream.id] = info;
            HalStream hal;
            hal.id = stream.id;
            hal.producerUsage = BufferUsage::CPU_WRITE_OFTEN;
            hal.consumerUsage = BufferUsage(0);
            hal.supportOffline = false;
            hal.enableHalBufferManager = false;
            if (info.kind == Kind::Rgba) {
                hal.overrideFormat = PixelFormat::RGBA_8888;
                hal.overrideDataSpace = Dataspace::SRGB;
                hal.maxBuffers = 4;
            } else {
                hal.overrideFormat = stream.format;
                hal.overrideDataSpace = stream.dataSpace;
                hal.maxBuffers = info.kind == Kind::Blob ? 2 : 4;
            }
            out->push_back(std::move(hal));
            ALOGI("camera %d stream %d format %d %dx%d size %lld", front_ ? 1 : 0, stream.id,
                  static_cast<int>(stream.format), stream.width, stream.height,
                  static_cast<long long>(stream.bufferSize));
        }
        return ScopedAStatus::ok();
    }

    // ---- filling buffers

    bool fill(const PendingBuffer& buffer, const StreamInfo& info, const Settings& settings, int32_t frame) {
        if (buffer.cached == nullptr) return false;
        if (buffer.fence >= 0) {
            pollfd p{buffer.fence, POLLIN, 0};
            ::poll(&p, 1, 1000);
        }
        const Pattern pattern(info.width, info.height, frame, front_);
        switch (info.kind) {
            case Kind::Rgba:
                return fillRgba(buffer.cached->hardware, pattern, info);
            case Kind::Yuv:
                return fillYuv(*buffer.cached, pattern, info);
            case Kind::Blob:
                return fillJpeg(*buffer.cached, pattern, info, settings);
        }
        return false;
    }

    static bool fillRgba(AHardwareBuffer* hardware, const Pattern& pattern, const StreamInfo& info) {
        void* address = nullptr;
        if (hardware == nullptr ||
            AHardwareBuffer_lock(hardware, AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1, nullptr, &address) != 0 ||
            address == nullptr) {
            ALOGE("RGBA lock failed");
            return false;
        }
        AHardwareBuffer_Desc desc{};
        AHardwareBuffer_describe(hardware, &desc);
        const uint32_t stride = desc.stride > 0 ? desc.stride : desc.width;
        uint32_t colors[3];
        for (int i = 0; i < 3; ++i) {
            const Rgb c = pattern.rgb(i);
            colors[i] = 0xFF000000u | (uint32_t{c.b} << 16) | (uint32_t{c.g} << 8) | c.r;
        }
        auto* pixels = static_cast<uint32_t*>(address);
        const int width = std::min<int>(info.width, static_cast<int>(desc.width));
        const int height = std::min<int>(info.height, static_cast<int>(desc.height));
        std::vector<uint8_t> line(static_cast<size_t>(pattern.width()));
        for (int y = 0; y < height; ++y) {
            pattern.row(y, line.data());
            uint32_t* row = pixels + static_cast<size_t>(y) * stride;
            for (int x = 0; x < width; ++x) row[x] = colors[line[x]];
        }
        AHardwareBuffer_unlock(hardware, nullptr);
        return true;
    }

    static bool fillYuv(const CachedBuffer& cached, const Pattern& pattern, const StreamInfo& info) {
        if (cached.map == nullptr || cached.mapSize < sizeof(dc_layout)) return false;
        const auto* layout = reinterpret_cast<const dc_layout*>(cached.map + cached.mapSize - sizeof(dc_layout));
        if (layout->magic != DC_LAYOUT_MAGIC || layout->width < static_cast<uint32_t>(info.width) ||
            layout->height < static_cast<uint32_t>(info.height)) {
            ALOGE("YUV buffer has no droidcrate layout (is the gralloc wrapper installed?)");
            return false;
        }
        uint8_t* yPlane = cached.map;
        uint8_t* vu = cached.map + layout->chroma_offset;
        const uint8_t luma[3] = {pattern.yuv(0).y, pattern.yuv(1).y, pattern.yuv(2).y};
        std::vector<uint8_t> line(static_cast<size_t>(pattern.width()));
        for (int y = 0; y < info.height; ++y) {
            pattern.row(y, line.data());
            uint8_t* row = yPlane + static_cast<size_t>(y) * layout->ystride;
            for (int x = 0; x < info.width; ++x) row[x] = luma[line[x]];
            if (y % 2 != 0) continue;
            uint8_t* chroma = vu + static_cast<size_t>(y / 2) * layout->cstride;
            for (int x = 0; x + 1 < info.width; x += 2) {
                const Yuv c = pattern.yuv(line[x]);
                chroma[x] = c.v;
                chroma[x + 1] = c.u;
            }
        }
        return true;
    }

    bool fillJpeg(const CachedBuffer& cached, const Pattern& pattern, const StreamInfo& info, const Settings& settings) {
        if (cached.map == nullptr) return false;
        size_t capacity = info.bufferSize > 0 ? static_cast<size_t>(info.bufferSize) : cached.mapSize;
        capacity = std::min(capacity, cached.mapSize);
        const std::vector<uint8_t> jpeg =
                jpeg_.encode(pattern, info.width, info.height, settings.jpegQuality, settings.jpegOrientation);
        const size_t trailer = 8;  // CameraBlob { blobId = JPEG (0x00FF), blobSizeBytes }
        if (capacity < trailer || jpeg.size() > capacity - trailer) {
            ALOGE("JPEG of %zu bytes does not fit a %zu-byte buffer", jpeg.size(), capacity);
            return false;
        }
        std::memcpy(cached.map, jpeg.data(), jpeg.size());
        const int32_t header[2] = {0x00FF, static_cast<int32_t>(jpeg.size())};
        std::memcpy(cached.map + capacity - trailer, header, trailer);
        ALOGI("JPEG %dx%d q%d rot %d: %zu bytes", info.width, info.height, settings.jpegQuality,
              settings.jpegOrientation, jpeg.size());
        return true;
    }

    // ---- buffer cache

    CachedBuffer* lookup(const StreamBuffer& buffer) {
        std::lock_guard<std::mutex> lock(mu_);
        const auto found = cache_.find(buffer.bufferId);
        if (found != cache_.end()) return &found->second;
        if (buffer.buffer.fds.empty()) {
            ALOGE("buffer %lld has no handle", static_cast<long long>(buffer.bufferId));
            return nullptr;
        }
        const auto info = streams_.find(buffer.streamId);
        if (info == streams_.end()) return nullptr;

        CachedBuffer cached;
        for (const auto& fd : buffer.buffer.fds) {
            if (fd.get() >= 0) {
                const int copy = ::dup(fd.get());
                if (copy >= 0) cached.fds.push_back(copy);
            }
        }
        cached.ints = buffer.buffer.ints;

        if (info->second.kind == Kind::Rgba) {
            cached.hardware = importRgba(buffer, info->second);
            if (cached.hardware == nullptr) {
                releaseCached(cached);
                return nullptr;
            }
        } else {
            // YUV and BLOB: map redroid's ashmem region directly (fd, then size among the ints)
            if (cached.fds.empty() || cached.ints.size() != DC_REDROID_HANDLE_INTS ||
                cached.ints[0] != DC_REDROID_HANDLE_MAGIC || cached.ints[DC_HANDLE_INT_SIZE] <= 0) {
                ALOGE("unexpected buffer handle (fds %zu, ints %zu)", cached.fds.size(), cached.ints.size());
                releaseCached(cached);
                return nullptr;
            }
            const size_t size = static_cast<size_t>(cached.ints[DC_HANDLE_INT_SIZE]);
            void* map = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, cached.fds[0], 0);
            if (map == MAP_FAILED) {
                ALOGE("mmap of a %zu-byte buffer failed", size);
                releaseCached(cached);
                return nullptr;
            }
            cached.map = static_cast<uint8_t*>(map);
            cached.mapSize = size;
        }
        auto inserted = cache_.emplace(buffer.bufferId, std::move(cached));
        return &inserted.first->second;
    }

    static AHardwareBuffer* importRgba(const StreamBuffer& buffer, const StreamInfo& info) {
        auto* native = static_cast<DcHandle*>(std::calloc(
                1, sizeof(DcHandle) + (buffer.buffer.fds.size() + buffer.buffer.ints.size()) * sizeof(int)));
        if (native == nullptr) return nullptr;
        native->version = static_cast<int>(sizeof(DcHandle));
        native->numFds = 0;
        for (const auto& fd : buffer.buffer.fds) {
            if (fd.get() >= 0) native->data[native->numFds++] = fd.get();
        }
        native->numInts = static_cast<int>(buffer.buffer.ints.size());
        for (size_t i = 0; i < buffer.buffer.ints.size(); ++i) {
            native->data[native->numFds + static_cast<int>(i)] = buffer.buffer.ints[i];
        }
        AHardwareBuffer_Desc desc{};
        desc.width = static_cast<uint32_t>(info.width);
        desc.height = static_cast<uint32_t>(info.height);
        desc.layers = 1;
        desc.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
        const uint64_t usages[] = {
                AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN,
                AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN | AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN,
                AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN | AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE,
        };
        AHardwareBuffer* hardware = nullptr;
        int rc = -1;
        if (auto* create = createFromHandle()) {
            for (uint64_t usage : usages) {
                desc.usage = usage;
                rc = create(&desc, native, kCreateClone, &hardware);
                if (rc == 0 && hardware != nullptr) break;
                hardware = nullptr;
            }
        }
        std::free(native);
        if (hardware == nullptr) ALOGE("createFromHandle failed rc=%d %dx%d", rc, info.width, info.height);
        return hardware;
    }

    void dropCaches(const std::vector<BufferCache>& caches) {
        std::lock_guard<std::mutex> lock(mu_);
        for (const auto& cache : caches) {
            const auto found = cache_.find(cache.bufferId);
            if (found == cache_.end()) continue;
            releaseCached(found->second);
            cache_.erase(found);
        }
    }

    static void releaseCached(CachedBuffer& cached) {
        if (cached.hardware != nullptr) AHardwareBuffer_release(cached.hardware);
        cached.hardware = nullptr;
        if (cached.map != nullptr) munmap(cached.map, cached.mapSize);
        cached.map = nullptr;
        for (int fd : cached.fds) ::close(fd);
        cached.fds.clear();
    }

    void releaseAllLocked() {
        for (auto& item : cache_) releaseCached(item.second);
        cache_.clear();
    }

    void shutdown() {
        bool expected = false;
        if (!stopped_.compare_exchange_strong(expected, true)) return;
        cv_.notify_all();
        if (worker_.joinable()) worker_.join();
        std::lock_guard<std::mutex> lock(mu_);
        releaseAllLocked();
    }

    // ---- the frame loop: one request per 33 ms, results in order

    void loop() {
        int64_t next = 0;
        for (;;) {
            Pending item;
            {
                std::unique_lock<std::mutex> lock(mu_);
                cv_.wait(lock, [this] { return stopped_.load() || !queue_.empty(); });
                if (queue_.empty()) return;
                item = std::move(queue_.front());
                queue_.pop_front();
                busy_ = true;
            }
            const bool hurry = stopped_.load() || flushing_;
            const int64_t now = bootTime();
            if (!hurry && next > now) {
                const int64_t wait = next - now;
                timespec ts{static_cast<time_t>(wait / 1000000000LL), static_cast<long>(wait % 1000000000LL)};
                nanosleep(&ts, nullptr);
            }
            const int64_t timestamp = bootTime();
            next = std::max(next + kFrameNs, timestamp);
            deliver(item, timestamp);
            {
                std::lock_guard<std::mutex> lock(mu_);
                busy_ = false;
            }
            idle_.notify_all();
        }
    }

    void deliver(Pending& item, int64_t timestamp) {
        ShutterMsg shutter;
        shutter.frameNumber = item.frameNumber;
        shutter.timestamp = timestamp;
        shutter.readoutTimestamp = timestamp;
        std::vector<NotifyMsg> notes;
        notes.push_back(NotifyMsg::make<NotifyMsg::Tag::shutter>(shutter));

        CaptureResult result;
        result.frameNumber = item.frameNumber;
        result.fmqResultSize = 0;
        result.partialResult = 1;
        result.inputBuffer.streamId = -1;  // no input buffer; streamId 0 makes cameraserver crash
        result.result = blob(resultMetadata(timestamp, item.settings));
        for (auto& buffer : item.buffers) {
            StreamInfo info;
            {
                std::lock_guard<std::mutex> lock(mu_);
                const auto found = streams_.find(buffer.streamId);
                if (found != streams_.end()) info = found->second;
            }
            StreamBuffer returned;
            returned.streamId = buffer.streamId;
            returned.bufferId = buffer.bufferId;
            returned.status = BufferStatus::ERROR;
            if (buffer.cached != nullptr) {
                for (int fd : buffer.cached->fds) {
                    const int copy = ::dup(fd);
                    if (copy >= 0) returned.buffer.fds.emplace_back(copy);
                }
                returned.buffer.ints = buffer.cached->ints;
                if (info.width > 0 && fill(buffer, info, item.settings, item.frameNumber)) {
                    returned.status = BufferStatus::OK;
                }
            }
            if (buffer.fence >= 0) ::close(buffer.fence);
            if (returned.status != BufferStatus::OK) {
                ErrorMsg error;
                error.frameNumber = item.frameNumber;
                error.errorStreamId = buffer.streamId;
                error.errorCode = ErrorCode::ERROR_BUFFER;
                notes.push_back(NotifyMsg::make<NotifyMsg::Tag::error>(error));
            }
            result.outputBuffers.push_back(std::move(returned));
        }
        if (item.frameNumber < 3 || item.frameNumber % 300 == 0) {
            ALOGI("camera %d frame %d: %zu buffers", front_ ? 1 : 0, item.frameNumber, result.outputBuffers.size());
        }
        std::vector<CaptureResult> results;
        results.push_back(std::move(result));
        if (callback_ != nullptr) {
            callback_->notify(notes);
            callback_->processCaptureResult(results);
        }
    }

    std::shared_ptr<ICameraDeviceCallback> callback_;
    const bool front_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::condition_variable idle_;
    std::map<int32_t, StreamInfo> streams_;
    std::map<int64_t, CachedBuffer> cache_;
    std::deque<Pending> queue_;
    Settings settings_;  // only touched on the binder thread that calls processCaptureRequest
    JpegEncoder jpeg_;   // only used on the worker thread
    std::thread worker_;
    std::atomic<bool> stopped_{false};
    bool busy_ = false;
    bool flushing_ = false;
};

class Device : public BnCameraDevice {
   public:
    explicit Device(bool front) : front_(front) {}

    ScopedAStatus getCameraCharacteristics(CameraMetadata* aidlReturn) override {
        *aidlReturn = blob(staticCharacteristics(front_));
        return ScopedAStatus::ok();
    }

    ScopedAStatus getPhysicalCameraCharacteristics(const std::string&, CameraMetadata*) override {
        return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }

    ScopedAStatus getResourceCost(CameraResourceCost* aidlReturn) override {
        aidlReturn->resourceCost = 50;
        return ScopedAStatus::ok();
    }

    ScopedAStatus isStreamCombinationSupported(const StreamConfiguration& streams, bool* aidlReturn) override {
        *aidlReturn = supportedCombination(streams.streams);
        return ScopedAStatus::ok();
    }

    ScopedAStatus open(const std::shared_ptr<ICameraDeviceCallback>& callback,
                       std::shared_ptr<ICameraDeviceSession>* aidlReturn) override {
        *aidlReturn = ndk::SharedRefBase::make<Session>(callback, front_);
        ALOGI("camera %d opened", front_ ? 1 : 0);
        return ScopedAStatus::ok();
    }

    ScopedAStatus openInjectionSession(const std::shared_ptr<ICameraDeviceCallback>&,
                                       std::shared_ptr<ICameraInjectionSession>*) override {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus setTorchMode(bool) override { return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION); }

    ScopedAStatus turnOnTorchWithStrengthLevel(int32_t) override {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus getTorchStrengthLevel(int32_t*) override {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus constructDefaultRequestSettings(RequestTemplate type, CameraMetadata* aidlReturn) override {
        if (type == RequestTemplate::ZERO_SHUTTER_LAG || type == RequestTemplate::MANUAL) {
            return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        *aidlReturn = blob(requestTemplate(type));
        return ScopedAStatus::ok();
    }

    ScopedAStatus isStreamCombinationWithSettingsSupported(const StreamConfiguration& streams,
                                                           bool* aidlReturn) override {
        return isStreamCombinationSupported(streams, aidlReturn);
    }

    ScopedAStatus getSessionCharacteristics(const StreamConfiguration&, CameraMetadata* aidlReturn) override {
        return getCameraCharacteristics(aidlReturn);
    }

   private:
    const bool front_;
};

constexpr const char* kDeviceNames[] = {"device@1.1/internal/0", "device@1.1/internal/1"};

class Provider : public BnCameraProvider {
   public:
    ScopedAStatus setCallback(const std::shared_ptr<ICameraProviderCallback>&) override { return ScopedAStatus::ok(); }

    ScopedAStatus getVendorTags(std::vector<VendorTagSection>* aidlReturn) override {
        aidlReturn->clear();
        return ScopedAStatus::ok();
    }

    ScopedAStatus getCameraIdList(std::vector<std::string>* aidlReturn) override {
        aidlReturn->assign(std::begin(kDeviceNames), std::end(kDeviceNames));
        return ScopedAStatus::ok();
    }

    ScopedAStatus getCameraDeviceInterface(const std::string& name, std::shared_ptr<ICameraDevice>* aidlReturn) override {
        for (size_t i = 0; i < 2; ++i) {
            if (name == kDeviceNames[i]) {
                *aidlReturn = ndk::SharedRefBase::make<Device>(i == 1);
                return ScopedAStatus::ok();
            }
        }
        return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }

    ScopedAStatus notifyDeviceStateChange(int64_t) override { return ScopedAStatus::ok(); }

    ScopedAStatus getConcurrentCameraIds(std::vector<ConcurrentCameraIdCombination>* aidlReturn) override {
        aidlReturn->clear();
        return ScopedAStatus::ok();
    }

    ScopedAStatus isConcurrentStreamCombinationSupported(const std::vector<CameraIdAndStreamCombination>&,
                                                         bool* aidlReturn) override {
        *aidlReturn = false;
        return ScopedAStatus::ok();
    }
};

using AddServiceFn = int (*)(AIBinder*, const char*);
using SetThreadsFn = bool (*)(uint32_t);
using VoidFn = void (*)();

void* binderSymbol(const char* name) {
    void* lib = dlopen("libbinder_ndk.so", RTLD_NOW);
    if (lib == nullptr) {
        ALOGE("dlopen libbinder_ndk: %s", dlerror());
        return nullptr;
    }
    void* symbol = dlsym(lib, name);
    if (symbol == nullptr) ALOGE("%s missing: %s", name, dlerror());
    return symbol;
}

}  // namespace

// The NDK r30 stub library omits these, but the device libbinder_ndk.so has them.
extern "C" {
binder_status_t AServiceManager_addService(AIBinder* binder, const char* instance) {
    static auto fn = reinterpret_cast<AddServiceFn>(binderSymbol("AServiceManager_addService"));
    return fn == nullptr ? STATUS_UNKNOWN_ERROR : fn(binder, instance);
}
bool ABinderProcess_setThreadPoolMaxThreadCount(uint32_t count) {
    static auto fn = reinterpret_cast<SetThreadsFn>(binderSymbol("ABinderProcess_setThreadPoolMaxThreadCount"));
    return fn != nullptr && fn(count);
}
void ABinderProcess_startThreadPool() {
    static auto fn = reinterpret_cast<VoidFn>(binderSymbol("ABinderProcess_startThreadPool"));
    if (fn != nullptr) fn();
}
void ABinderProcess_joinThreadPool() {
    static auto fn = reinterpret_cast<VoidFn>(binderSymbol("ABinderProcess_joinThreadPool"));
    if (fn != nullptr) fn();
}
}

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();
    auto provider = ndk::SharedRefBase::make<Provider>();
    const binder_status_t status = AServiceManager_addService(provider->asBinder().get(), kServiceName);
    ALOGI("registered %s (%d)", kServiceName, status);
    if (status != STATUS_OK) return 1;
    ABinderProcess_joinThreadPool();
    return 0;
}

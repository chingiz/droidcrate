// AIDL camera provider for the droidcrate box. One back camera. Preview streams are
// filled as RGBA_8888, which is a format redroid's gralloc already allocates.
// YUV is not advertised: gralloc on this image rejects it.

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
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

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

constexpr char kDeviceName[] = "device@1.1/internal/0";
constexpr char kServiceName[] = "android.hardware.camera.provider.ICameraProvider/internal/0";
constexpr int kActiveW = 1920;
constexpr int kActiveH = 2400;
constexpr int kCreateClone = 3;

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

enum MetaType : uint8_t { T_BYTE = 0, T_INT32 = 1, T_FLOAT = 2, T_INT64 = 3, T_RATIONAL = 5 };

struct MetaEntry {
    uint32_t tag;
    uint32_t count;
    uint32_t data;
    uint8_t type;
    uint8_t reserved[3];
};
static_assert(sizeof(MetaEntry) == 16, "camera metadata entry is 16 bytes");

class Meta {
   public:
    void add(uint32_t tag, MetaType type, const void* bytes, size_t count) {
        size_t element = 1;
        if (type == T_INT32 || type == T_FLOAT) element = 4;
        if (type == T_INT64 || type == T_RATIONAL) element = 8;
        const size_t payload = element * count;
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
        auto put = [&](uint32_t offset, uint32_t value) {
            std::memcpy(out.data() + offset, &value, 4);
        };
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

struct Rational {
    int32_t numerator;
    int32_t denominator;
};

void addControls(Meta& meta) {
    const uint8_t b0 = 0, b1 = 1, b2 = 2, b3 = 3;
    meta.add(TAG_CONTROL_MODE, T_BYTE, b1);
    meta.add(TAG_CONTROL_AE_MODE, T_BYTE, b1);
    meta.add(TAG_CONTROL_AE_ANTIBANDING_MODE, T_BYTE, b3);
    meta.add(TAG_CONTROL_AE_EXPOSURE_COMPENSATION, T_INT32, int32_t{0});
    meta.add(TAG_CONTROL_AE_LOCK, T_BYTE, b0);
    const int32_t fps[] = {15, 30};
    meta.add(TAG_CONTROL_AE_TARGET_FPS_RANGE, T_INT32, fps, 2);
    meta.add(TAG_CONTROL_AE_PRECAPTURE_TRIGGER, T_BYTE, b0);
    meta.add(TAG_CONTROL_AF_MODE, T_BYTE, b0);
    meta.add(TAG_CONTROL_AF_TRIGGER, T_BYTE, b0);
    meta.add(TAG_CONTROL_AWB_MODE, T_BYTE, b1);
    meta.add(TAG_CONTROL_AWB_LOCK, T_BYTE, b0);
    meta.add(TAG_CONTROL_CAPTURE_INTENT, T_BYTE, b1);
    meta.add(TAG_CONTROL_EFFECT_MODE, T_BYTE, b0);
    meta.add(TAG_CONTROL_SCENE_MODE, T_BYTE, b0);
    meta.add(TAG_CONTROL_VIDEO_STABILIZATION_MODE, T_BYTE, b0);
    meta.add(TAG_FLASH_MODE, T_BYTE, b0);
    meta.add(TAG_LENS_OPTICAL_STABILIZATION_MODE, T_BYTE, b0);
    meta.add(TAG_LENS_FOCUS_DISTANCE, T_FLOAT, 0.f);
    const int32_t crop[] = {0, 0, kActiveW, kActiveH};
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
    (void)b2;
}

std::vector<uint8_t> requestTemplate() {
    Meta meta;
    addControls(meta);
    return meta.finish();
}

std::vector<uint8_t> resultMetadata(int64_t timestamp) {
    Meta meta;
    addControls(meta);
    meta.add(TAG_SENSOR_TIMESTAMP, T_INT64, timestamp);
    meta.add(TAG_SENSOR_EXPOSURE_TIME, T_INT64, int64_t{10000000});
    meta.add(TAG_SENSOR_FRAME_DURATION, T_INT64, int64_t{33333333});
    meta.add(TAG_SENSOR_SENSITIVITY, T_INT32, int32_t{100});
    meta.add(TAG_SENSOR_ROLLING_SHUTTER_SKEW, T_INT64, int64_t{0});
    const uint8_t ae = 2, af = 0, awb = 2, flash = 0, lens = 0, depth = 1;
    meta.add(TAG_CONTROL_AE_STATE, T_BYTE, ae);
    meta.add(TAG_CONTROL_AF_STATE, T_BYTE, af);
    meta.add(TAG_CONTROL_AWB_STATE, T_BYTE, awb);
    meta.add(TAG_FLASH_STATE, T_BYTE, flash);
    meta.add(TAG_LENS_STATE, T_BYTE, lens);
    meta.add(TAG_REQUEST_PIPELINE_DEPTH, T_BYTE, depth);
    meta.add(TAG_STATISTICS_HOT_PIXEL_MAP_MODE, T_BYTE, uint8_t{0});
    meta.add(TAG_STATISTICS_LENS_SHADING_MAP_MODE, T_BYTE, uint8_t{0});
    return meta.finish();
}

std::vector<uint8_t> staticCharacteristics() {
    Meta meta;
    const uint8_t zero = 0, one = 1;
    const uint8_t aberration[] = {0};
    meta.add(TAG_COLOR_CORRECTION_AVAILABLE_ABERRATION_MODES, T_BYTE, aberration, 1);
    const uint8_t antibanding[] = {3, 0};
    meta.add(TAG_CONTROL_AE_AVAILABLE_ANTIBANDING_MODES, T_BYTE, antibanding, 2);
    const uint8_t aeModes[] = {1, 0};
    meta.add(TAG_CONTROL_AE_AVAILABLE_MODES, T_BYTE, aeModes, 2);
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
    meta.add(TAG_LENS_FACING, T_BYTE, one);
    const float aperture[] = {2.0f};
    meta.add(TAG_LENS_INFO_AVAILABLE_APERTURES, T_FLOAT, aperture, 1);
    const float density[] = {0.f};
    meta.add(TAG_LENS_INFO_AVAILABLE_FILTER_DENSITIES, T_FLOAT, density, 1);
    const float focal[] = {2.8f};
    meta.add(TAG_LENS_INFO_AVAILABLE_FOCAL_LENGTHS, T_FLOAT, focal, 1);
    meta.add(TAG_LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION, T_BYTE, zero);
    meta.add(TAG_LENS_INFO_HYPERFOCAL_DISTANCE, T_FLOAT, 0.f);
    meta.add(TAG_LENS_INFO_MINIMUM_FOCUS_DISTANCE, T_FLOAT, 0.f);
    meta.add(TAG_LENS_INFO_FOCUS_DISTANCE_CALIBRATION, T_BYTE, zero);
    meta.add(TAG_NOISE_REDUCTION_AVAILABLE_NOISE_REDUCTION_MODES, T_BYTE, zero);
    meta.add(TAG_REQUEST_AVAILABLE_CAPABILITIES, T_BYTE, zero);
    const int32_t outputs[] = {0, 1, 0};
    meta.add(TAG_REQUEST_MAX_NUM_OUTPUT_STREAMS, T_INT32, outputs, 3);
    meta.add(TAG_REQUEST_MAX_NUM_INPUT_STREAMS, T_INT32, int32_t{0});
    meta.add(TAG_REQUEST_PARTIAL_RESULT_COUNT, T_INT32, int32_t{1});
    meta.add(TAG_REQUEST_PIPELINE_MAX_DEPTH, T_BYTE, one);
    meta.add(TAG_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, T_FLOAT, 1.f);
    const int32_t sizes[][2] = {{640, 480}, {1280, 720}, {1920, 1080},
                                {1080, 1920}, {1080, 2400}, {1920, 2400}};
    const int32_t formats[] = {static_cast<int32_t>(PixelFormat::IMPLEMENTATION_DEFINED),
                               static_cast<int32_t>(PixelFormat::RGBA_8888)};
    std::vector<int32_t> configs;
    std::vector<int64_t> durations;
    std::vector<int64_t> stalls;
    for (int format : formats) {
        for (const auto& size : sizes) {
            configs.insert(configs.end(), {format, size[0], size[1], 0});
            durations.insert(durations.end(), {format, size[0], size[1], 33333333});
            stalls.insert(stalls.end(), {format, size[0], size[1], 0});
        }
    }
    meta.addi32s(TAG_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, configs);
    meta.add(TAG_SCALER_AVAILABLE_MIN_FRAME_DURATIONS, T_INT64, durations.data(), durations.size());
    meta.add(TAG_SCALER_AVAILABLE_STALL_DURATIONS, T_INT64, stalls.data(), stalls.size());
    meta.add(TAG_SCALER_CROPPING_TYPE, T_BYTE, zero);
    const int32_t active[] = {0, 0, kActiveW, kActiveH};
    meta.add(TAG_SENSOR_INFO_ACTIVE_ARRAY_SIZE, T_INT32, active, 4);
    meta.add(TAG_SENSOR_INFO_PRE_CORRECTION_ACTIVE_ARRAY_SIZE, T_INT32, active, 4);
    const int32_t pixels[] = {kActiveW, kActiveH};
    meta.add(TAG_SENSOR_INFO_PIXEL_ARRAY_SIZE, T_INT32, pixels, 2);
    const int32_t iso[] = {50, 800};
    meta.add(TAG_SENSOR_INFO_SENSITIVITY_RANGE, T_INT32, iso, 2);
    meta.add(TAG_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT, T_BYTE, zero);
    const int64_t exposure[] = {1000000, 100000000};
    meta.add(TAG_SENSOR_INFO_EXPOSURE_TIME_RANGE, T_INT64, exposure, 2);
    meta.add(TAG_SENSOR_INFO_MAX_FRAME_DURATION, T_INT64, int64_t{200000000});
    const float physical[] = {3.2f, 4.0f};
    meta.add(TAG_SENSOR_INFO_PHYSICAL_SIZE, T_FLOAT, physical, 2);
    meta.add(TAG_SENSOR_INFO_WHITE_LEVEL, T_INT32, int32_t{1023});
    meta.add(TAG_SENSOR_INFO_TIMESTAMP_SOURCE, T_BYTE, zero);
    meta.add(TAG_SENSOR_ORIENTATION, T_INT32, int32_t{90});
    meta.add(TAG_SENSOR_AVAILABLE_TEST_PATTERN_MODES, T_INT32, int32_t{0});
    meta.add(TAG_STATISTICS_INFO_AVAILABLE_FACE_DETECT_MODES, T_BYTE, zero);
    meta.add(TAG_STATISTICS_INFO_MAX_FACE_COUNT, T_INT32, int32_t{0});
    meta.add(TAG_TONEMAP_AVAILABLE_TONE_MAP_MODES, T_BYTE, one);
    meta.add(TAG_INFO_SUPPORTED_HARDWARE_LEVEL, T_BYTE, zero);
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
    const uint32_t extra[] = {TAG_SENSOR_TIMESTAMP,          TAG_SENSOR_EXPOSURE_TIME,
                              TAG_SENSOR_FRAME_DURATION,     TAG_SENSOR_SENSITIVITY,
                              TAG_SENSOR_ROLLING_SHUTTER_SKEW, TAG_CONTROL_AE_STATE,
                              TAG_CONTROL_AF_STATE,          TAG_CONTROL_AWB_STATE,
                              TAG_FLASH_STATE,               TAG_LENS_STATE,
                              TAG_REQUEST_PIPELINE_DEPTH,    TAG_STATISTICS_HOT_PIXEL_MAP_MODE,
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

bool previewFormat(PixelFormat format) {
    return format == PixelFormat::IMPLEMENTATION_DEFINED || format == PixelFormat::RGBA_8888;
}

struct DcHandle {
    int version;
    int numFds;
    int numInts;
    int data[];
};

using CreateFromHandleFn = int (*)(const AHardwareBuffer_Desc*, const DcHandle*, int32_t,
                                   AHardwareBuffer**);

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
    int32_t width;
    int32_t height;
};

struct Delivered {
    std::vector<NotifyMsg> notes;
    std::vector<CaptureResult> results;
};

struct CachedBuffer {
    AHardwareBuffer* hardware = nullptr;
    std::vector<int> fds;
    std::vector<int32_t> ints;
};

class Session : public BnCameraDeviceSession {
   public:
    explicit Session(const std::shared_ptr<ICameraDeviceCallback>& callback) : callback_(callback) {
        worker_ = std::thread([this] { loop(); });
    }

    ~Session() override { shutdown(); }

    ScopedAStatus close() override {
        shutdown();
        return ScopedAStatus::ok();
    }

    ScopedAStatus configureStreams(const StreamConfiguration& requested,
                                   std::vector<HalStream>* aidlReturn) override {
        return configure(requested, aidlReturn);
    }

    ScopedAStatus configureStreamsV2(const StreamConfiguration& requested,
                                     ConfigureStreamsRet* aidlReturn) override {
        return configure(requested, &aidlReturn->halStreams);
    }

    ScopedAStatus constructDefaultRequestSettings(RequestTemplate, CameraMetadata* aidlReturn) override {
        *aidlReturn = blob(requestTemplate());
        return ScopedAStatus::ok();
    }

    ScopedAStatus flush() override { return ScopedAStatus::ok(); }

    ScopedAStatus getCaptureRequestMetadataQueue(
            MQDescriptor<int8_t, SynchronizedReadWrite>* aidlReturn) override {
        *aidlReturn = MQDescriptor<int8_t, SynchronizedReadWrite>{};
        aidlReturn->quantum = 1;
        return ScopedAStatus::ok();
    }

    ScopedAStatus getCaptureResultMetadataQueue(
            MQDescriptor<int8_t, SynchronizedReadWrite>* aidlReturn) override {
        *aidlReturn = MQDescriptor<int8_t, SynchronizedReadWrite>{};
        aidlReturn->quantum = 1;
        return ScopedAStatus::ok();
    }

    ScopedAStatus isReconfigurationRequired(const CameraMetadata&, const CameraMetadata&,
                                            bool* aidlReturn) override {
        *aidlReturn = false;
        return ScopedAStatus::ok();
    }

    ScopedAStatus processCaptureRequest(const std::vector<CaptureRequest>& requests,
                                        const std::vector<BufferCache>& cachesToRemove,
                                        int32_t* aidlReturn) override {
        dropCaches(cachesToRemove);
        Delivered delivered;
        for (const auto& request : requests) {
            const int64_t timestamp = bootTime();
            ShutterMsg shutter;
            shutter.frameNumber = request.frameNumber;
            shutter.timestamp = timestamp;
            shutter.readoutTimestamp = timestamp;
            delivered.notes.push_back(NotifyMsg::make<NotifyMsg::Tag::shutter>(shutter));

            CaptureResult result;
            result.frameNumber = request.frameNumber;
            result.fmqResultSize = 0;
            result.partialResult = 1;
            // streamId -1 tells cameraserver this result has no input buffer.
            result.inputBuffer.streamId = -1;
            result.result = blob(resultMetadata(timestamp));
            for (const auto& output : request.outputBuffers) {
                result.outputBuffers.push_back(takeBuffer(output, request.frameNumber));
            }
            delivered.results.push_back(std::move(result));
        }
        {
            std::lock_guard<std::mutex> lock(mu_);
            queue_.push_back(std::move(delivered));
        }
        cv_.notify_one();
        *aidlReturn = static_cast<int32_t>(requests.size());
        return ScopedAStatus::ok();
    }

    ScopedAStatus signalStreamFlush(const std::vector<int32_t>&, int32_t) override {
        return ScopedAStatus::ok();
    }

    ScopedAStatus switchToOffline(const std::vector<int32_t>&, CameraOfflineSessionInfo*,
                                  std::shared_ptr<ICameraOfflineSession>*) override {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus repeatingRequestEnd(int32_t, const std::vector<int32_t>&) override {
        return ScopedAStatus::ok();
    }

   private:
    ScopedAStatus configure(const StreamConfiguration& requested, std::vector<HalStream>* out) {
        std::lock_guard<std::mutex> lock(mu_);
        releaseAllLocked();
        streams_.clear();
        out->clear();
        for (const auto& stream : requested.streams) {
            if (stream.streamType != StreamType::OUTPUT || !previewFormat(stream.format)) {
                ALOGE("rejected stream %d format %d type %d", stream.id,
                      static_cast<int>(stream.format), static_cast<int>(stream.streamType));
                return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
            }
            streams_[stream.id] = StreamInfo{stream.width, stream.height};
            HalStream hal;
            hal.id = stream.id;
            hal.overrideFormat = PixelFormat::RGBA_8888;
            hal.producerUsage = BufferUsage::CPU_WRITE_OFTEN;
            hal.consumerUsage = BufferUsage(0);
            hal.maxBuffers = 4;
            hal.overrideDataSpace = Dataspace::SRGB;
            hal.supportOffline = false;
            hal.enableHalBufferManager = false;
            out->push_back(std::move(hal));
            ALOGI("stream %d %dx%d -> RGBA", stream.id, stream.width, stream.height);
        }
        return ScopedAStatus::ok();
    }

    StreamBuffer takeBuffer(const StreamBuffer& buffer, int32_t frame) {
        StreamBuffer returned;
        returned.streamId = buffer.streamId;
        returned.bufferId = buffer.bufferId;
        returned.status = BufferStatus::ERROR;
        CachedBuffer* cached = lookup(buffer);
        if (cached == nullptr) return returned;
        for (int fd : cached->fds) {
            const int copy = ::dup(fd);
            if (copy >= 0) returned.buffer.fds.emplace_back(copy);
        }
        returned.buffer.ints = cached->ints;
        if (fill(cached->hardware, frame)) returned.status = BufferStatus::OK;
        return returned;
    }

    bool fill(AHardwareBuffer* hardware, int32_t frame) {
        void* address = nullptr;
        const int locked = AHardwareBuffer_lock(hardware, AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1,
                                                nullptr, &address);
        if (locked != 0 || address == nullptr) {
            ALOGE("lock failed %d frame %d", locked, frame);
            return false;
        }
        AHardwareBuffer_Desc desc{};
        AHardwareBuffer_describe(hardware, &desc);
        const uint32_t stride = desc.stride > 0 ? desc.stride : desc.width;
        auto* pixels = static_cast<uint32_t*>(address);
        const int bar = static_cast<int>(frame * 17 % std::max(desc.width, 1u));
        for (uint32_t y = 0; y < desc.height; ++y) {
            uint32_t* row = pixels + static_cast<size_t>(y) * stride;
            for (uint32_t x = 0; x < desc.width; ++x) {
                const int dx = static_cast<int>(x) - static_cast<int>(desc.width) / 2;
                const int dy = static_cast<int>(y) - static_cast<int>(desc.height) / 2;
                const bool face = dx * dx * 4 + dy * dy < static_cast<int>(desc.width * desc.width) / 10;
                uint32_t color = face ? 0xFF7090C0u : 0xFF202020u;
                if (std::abs(static_cast<int>(x) - bar) < 12) color = 0xFF40C040u;
                row[x] = color;
            }
        }
        AHardwareBuffer_unlock(hardware, nullptr);
        if (frame < 3 || frame % 30 == 0) {
            ALOGI("frame %d %ux%u stride %u", frame, desc.width, desc.height, stride);
        }
        return true;
    }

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
        auto* native = static_cast<DcHandle*>(
                std::calloc(1, sizeof(DcHandle) + (buffer.buffer.fds.size() + buffer.buffer.ints.size()) * sizeof(int)));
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
        if (!loggedHandle_) {
            loggedHandle_ = true;
            ALOGI("handle fds=%d ints=%d", native->numFds, native->numInts);
            for (int i = 0; i < native->numInts && i < 12; ++i) {
                ALOGI("  int[%d]=%d", i, native->data[native->numFds + i]);
            }
        }
        AHardwareBuffer_Desc desc{};
        desc.width = static_cast<uint32_t>(info->second.width);
        desc.height = static_cast<uint32_t>(info->second.height);
        desc.layers = 1;
        desc.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
        const uint64_t usages[] = {
                AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN,
                AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN | AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN,
                AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN | AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE,
        };
        AHardwareBuffer* hardware = nullptr;
        int rc = -1;
        auto* create = createFromHandle();
        if (create != nullptr) {
            for (uint64_t usage : usages) {
                desc.usage = usage;
                rc = create(&desc, native, kCreateClone, &hardware);
                if (rc == 0 && hardware != nullptr) break;
                hardware = nullptr;
            }
        }
        std::free(native);
        if (hardware == nullptr) {
            ALOGE("createFromHandle failed rc=%d %dx%d", rc, info->second.width, info->second.height);
            return nullptr;
        }
        CachedBuffer cached;
        cached.hardware = hardware;
        for (const auto& fd : buffer.buffer.fds) {
            if (fd.get() >= 0) {
                const int copy = ::dup(fd.get());
                if (copy >= 0) cached.fds.push_back(copy);
            }
        }
        cached.ints = buffer.buffer.ints;
        if (buffer.bufferId == 0) {
            // One-shot buffers are not cached. The caller still needs the handle
            // copy, so keep it under id 0 only for this call and leak nothing:
            // bufferId 0 is not reused by the framework.
        }
        auto inserted = cache_.emplace(buffer.bufferId, std::move(cached));
        return &inserted.first->second;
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

    void loop() {
        for (;;) {
            Delivered delivered;
            {
                std::unique_lock<std::mutex> lock(mu_);
                cv_.wait(lock, [this] { return stopped_.load() || !queue_.empty(); });
                if (queue_.empty()) return;
                delivered = std::move(queue_.front());
                queue_.erase(queue_.begin());
            }
            if (callback_ != nullptr) {
                callback_->notify(delivered.notes);
                callback_->processCaptureResult(delivered.results);
            }
        }
    }

    static int64_t bootTime() {
        timespec now{};
        clock_gettime(CLOCK_BOOTTIME, &now);
        return static_cast<int64_t>(now.tv_sec) * 1000000000LL + now.tv_nsec;
    }

    std::shared_ptr<ICameraDeviceCallback> callback_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::map<int32_t, StreamInfo> streams_;
    std::map<int64_t, CachedBuffer> cache_;
    std::vector<Delivered> queue_;
    std::thread worker_;
    std::atomic<bool> stopped_{false};
    bool loggedHandle_ = false;
};

class Device : public BnCameraDevice {
   public:
    ScopedAStatus getCameraCharacteristics(CameraMetadata* aidlReturn) override {
        *aidlReturn = blob(staticCharacteristics());
        return ScopedAStatus::ok();
    }

    ScopedAStatus getPhysicalCameraCharacteristics(const std::string&, CameraMetadata*) override {
        return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }

    ScopedAStatus getResourceCost(CameraResourceCost* aidlReturn) override {
        aidlReturn->resourceCost = 50;
        return ScopedAStatus::ok();
    }

    ScopedAStatus isStreamCombinationSupported(const StreamConfiguration& streams,
                                               bool* aidlReturn) override {
        *aidlReturn = true;
        for (const auto& stream : streams.streams) {
            if (stream.streamType != StreamType::OUTPUT || !previewFormat(stream.format)) *aidlReturn = false;
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus open(const std::shared_ptr<ICameraDeviceCallback>& callback,
                       std::shared_ptr<ICameraDeviceSession>* aidlReturn) override {
        *aidlReturn = ndk::SharedRefBase::make<Session>(callback);
        ALOGI("opened");
        return ScopedAStatus::ok();
    }

    ScopedAStatus openInjectionSession(const std::shared_ptr<ICameraDeviceCallback>&,
                                       std::shared_ptr<ICameraInjectionSession>*) override {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus setTorchMode(bool) override {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus turnOnTorchWithStrengthLevel(int32_t) override {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus getTorchStrengthLevel(int32_t*) override {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus constructDefaultRequestSettings(RequestTemplate, CameraMetadata* aidlReturn) override {
        *aidlReturn = blob(requestTemplate());
        return ScopedAStatus::ok();
    }

    ScopedAStatus isStreamCombinationWithSettingsSupported(const StreamConfiguration& streams,
                                                           bool* aidlReturn) override {
        return isStreamCombinationSupported(streams, aidlReturn);
    }

    ScopedAStatus getSessionCharacteristics(const StreamConfiguration&, CameraMetadata* aidlReturn) override {
        return getCameraCharacteristics(aidlReturn);
    }
};

class Provider : public BnCameraProvider {
   public:
    ScopedAStatus setCallback(const std::shared_ptr<ICameraProviderCallback>&) override {
        return ScopedAStatus::ok();
    }

    ScopedAStatus getVendorTags(std::vector<VendorTagSection>* aidlReturn) override {
        aidlReturn->clear();
        return ScopedAStatus::ok();
    }

    ScopedAStatus getCameraIdList(std::vector<std::string>* aidlReturn) override {
        *aidlReturn = {kDeviceName};
        return ScopedAStatus::ok();
    }

    ScopedAStatus getCameraDeviceInterface(const std::string& name,
                                           std::shared_ptr<ICameraDevice>* aidlReturn) override {
        if (name != kDeviceName) return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        *aidlReturn = ndk::SharedRefBase::make<Device>();
        return ScopedAStatus::ok();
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

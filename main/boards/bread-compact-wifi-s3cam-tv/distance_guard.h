#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

namespace tv {

// Nominal presets for a QVGA preview. The lens and the viewer's face width vary,
// so these are starting points, never distance measurements.
struct Preset {
    int decimeters;
    int reference;
};
inline constexpr std::array<Preset, 4> kPresets{{{10, 33}, {15, 22}, {20, 16}, {25, 13}}};
inline constexpr int kDefaultReference = kPresets[2].reference;

struct Faces {
    int count = 0;
    int width = 0;
    bool cropped = false;
    int x = 0;
    int y = 0;
    int height = 0;

    void Add(int left, int top, int right, int bottom, float score) {
        if (!(score >= 0.55f) || left < 0 || top < 0 || right > 320 || bottom > 240 ||
            right <= left || bottom <= top) {
            return;
        }
        ++count;
        if (right - left > width) {
            width = right - left;
            x = left;
            y = top;
            height = bottom - top;
        }
        cropped |= left <= 1 || top <= 1 || right >= 318 || bottom >= 238;
    }
};

enum class State {
    Countdown,
    Measuring,
    OneFaceOnly,
    HoldStill,
    Retry,
    SaveFailed,
    Saved,
    NoFace,
    Normal,
    Approaching,
    TooClose,
    CameraError,
    PairWifi,
    OpenPage,
    WifiError
};

struct Feedback {
    State state;
    bool speak = false;
    int progress = 0;  // 0..100
};

class DistanceGuard {
public:
    explicit DistanceGuard(int reference)
        : reference_(Valid(reference) ? reference : kDefaultReference) {}

    int Reference() const { return reference_; }
    bool Calibrating() const { return start_ >= 0; }
    int TriggerWidth() const {
        // One pixel of jitter can exceed 8% for a small face.
        return std::max(reference_ + 2, (reference_ * 108 + 99) / 100);
    }

    int PresetDm() const {
        for (const auto& preset : kPresets) {
            if (preset.reference == reference_) {
                return preset.decimeters;
            }
        }
        return 0;
    }

    template <class Save>
    bool SetPreset(int64_t now, int decimeters, Save save) {
        for (const auto& preset : kPresets) {
            if (preset.decimeters == decimeters) {
                if (preset.reference != reference_ && !save(preset.reference)) {
                    Message(now, State::SaveFailed);
                    return false;
                }
                reference_ = preset.reference;
                start_ = -1;
                message_until_ = 0;
                ResetAlert();
                return true;
            }
        }
        return false;
    }

    void Calibrate(int64_t now) {
        ResetAlert();
        start_ = now;
        samples_ = 0;
        message_until_ = 0;
    }

    void CancelCalibration() {
        if (Calibrating()) {
            start_ = -1;
            ResetAlert();
        }
    }

    // All timestamps are monotonic milliseconds. Persist only a stable single-face median.
    template <class Save>
    Feedback Update(int64_t now, Faces faces, Save save) {
        if (now - last_frame_ > kMaxGap) {
            ResetAlert();
            samples_ = 0;
        }
        last_frame_ = now;
        if (start_ >= 0) {
            auto elapsed = now - start_;
            if (elapsed < 5000) {
                return {State::Countdown, false, static_cast<int>(elapsed / 50)};
            }
            if (elapsed >= 17000) {
                return Message(now, State::Retry);
            }
            if (faces.count != 1 || faces.cropped || !Valid(faces.width)) {
                samples_ = 0;
                return {faces.count > 1 ? State::OneFaceOnly : State::Measuring};
            }
            if (samples_ == 0 || now - sampled_at_ >= 300) {
                sampled_at_ = now;
                widths_[samples_++] = faces.width;
                if (samples_ == widths_.size()) {
                    auto sorted = widths_;
                    std::sort(sorted.begin(), sorted.end());
                    const int median = sorted[sorted.size() / 2];
                    // Ignore one outlier at either end, reject walking toward the lens.
                    if (100 * (sorted[5] - sorted[1]) <= 18 * median) {
                        if (!save(median)) {
                            return Message(now, State::SaveFailed);
                        }
                        reference_ = median;
                        return Message(now, State::Saved);
                    }
                    samples_ = 0;
                }
            }
            return {State::HoldStill, false, static_cast<int>(100 * samples_ / widths_.size())};
        }
        if (now < message_until_) {
            return {message_};
        }
        if (faces.count == 0) {
            if (now - last_seen_ > kMaxGap) {
                ResetAlert();
            }
            return {State::NoFace};
        }
        if (now - last_seen_ > kMaxGap) {
            ResetAlert();
        }
        last_seen_ = now;
        if (faces.width >= TriggerWidth()) {
            far_since_ = -1;
            if (near_since_ < 0) {
                near_since_ = now;
            }
            if (now - near_since_ >= 3000) {
                warning_ = true;
                if (now >= next_voice_) {
                    next_voice_ = now + 25000;
                    return {State::TooClose, true};
                }
            }
        } else if (faces.width <= reference_ + 1) {
            if (far_since_ < 0) {
                far_since_ = now;
            }
            if (!warning_ || now - far_since_ >= 1500) {
                ResetAlert();
            }
        } else {
            far_since_ = -1;
            if (!warning_) {
                near_since_ = -1;
            }
        }
        if (warning_) {
            return {State::TooClose};
        }
        if (near_since_ >= 0) {
            return {State::Approaching, false, static_cast<int>((now - near_since_) / 30)};
        }
        return {State::Normal};
    }

private:
    static constexpr int kMaxGap = 1600;
    static bool Valid(int width) { return width >= 12 && width <= 200; }

    Feedback Message(int64_t now, State state) {
        start_ = -1;
        message_ = state;
        message_until_ = now + 2500;
        return {state};
    }

    void ResetAlert() {
        near_since_ = far_since_ = -1;
        warning_ = false;
    }

    int reference_;
    int64_t start_ = -1;
    int64_t sampled_at_ = 0;
    std::array<int, 7> widths_{};
    size_t samples_ = 0;
    State message_ = State::NoFace;
    int64_t message_until_ = 0;
    int64_t last_frame_ = 0;
    int64_t last_seen_ = 0;
    int64_t near_since_ = -1;
    int64_t far_since_ = -1;
    int64_t next_voice_ = 0;
    bool warning_ = false;
};

}  // namespace tv

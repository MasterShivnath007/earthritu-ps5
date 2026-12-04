// Screensaver state machine.
//
// Normal -> LabelsHidden (first Circle press, today's label toggle) ->
// Screensaver (second Circle press).  Any input exits; the exiting input is
// swallowed until everything is released plus 200 ms, and the first 400 ms
// after entering is ignored.  This class has no GL and no platform calls, so
// it is unit-tested directly (tests/tests.cpp).
#pragma once

#include <cmath>

namespace nimbus {

enum class UiMode { Normal = 0, LabelsHidden = 1, Screensaver = 2 };

// ---- Screensaver vignette config (Phase 2) ---------------------------------
// Single config block for the background darkening.  The vignette is a smooth
// bottom-to-top gradient plus an elliptical falloff anchored at the bottom-left
// corner.  max_alpha is the maximum combined opacity; radius_x/y are the
// ellipse radii as fractions of screen size (the falloff reaches exactly 0,
// zero slope, at the ellipse edge).  exposure_dip is the global scene dim.
struct SaverVignetteConfig {
    float max_alpha = 0.35f;        // maximum combined opacity at bottom-left
    float radius_x = 1.05f;         // ellipse radius X (fraction of screen width)
    float radius_y = 1.10f;         // ellipse radius Y (fraction of screen height)
    float exposure_dip = 0.12f;     // global scene dim (0.12 = 12%)
    // Falloff curve: smoothstep(0,1,d) in the shader (zero slope at both ends).
};
inline constexpr SaverVignetteConfig kSaverVignette{};

// A normalised view of one frame of controller input, decoupled from the
// platform struct so the tests can drive it by hand.
struct SaverInput {
    bool pressed = false;      // any button down-edge this frame
    bool held = false;         // any button currently down
    bool mouse_click = false;  // mouse press, or touchpad touch
    bool analog_high = false;  // a trigger or stick is past its threshold
};

class SaverState {
public:
    static constexpr double kGraceSeconds = 0.40;    // input ignored after entering
    static constexpr double kSwallowSeconds = 0.20;  // hold-off after the last release
    static constexpr float kTriggerThreshold = 0.25f;
    static constexpr float kStickThreshold = 0.25f;

    UiMode mode() const { return mode_; }
    bool active() const { return mode_ == UiMode::Screensaver; }
    // True while the panel should still be drawn (including the exit fade).
    bool visible() const { return mode_ == UiMode::Screensaver || progress_.value > 0.003f; }

    // Entering from the idle timer keeps the interface visible on the way back.
    void set_restore_mode(UiMode mode) { restore_ = mode; }
    UiMode restore_mode() const { return restore_; }

    // Circle edge outside the screensaver.  Returns the mode after the press.
    UiMode press_circle(double now) {
        if (mode_ == UiMode::Normal) {
            mode_ = UiMode::LabelsHidden;
            restore_ = UiMode::LabelsHidden;
        } else if (mode_ == UiMode::LabelsHidden) {
            mode_ = UiMode::Screensaver;
            restore_ = UiMode::LabelsHidden;
            entered_at_ = now;
            ready_at_ = now + kGraceSeconds;
            prev_analog_ = false;
            awaiting_release_ = false;
        }
        return mode_;
    }

    // LabelsHidden is only the first step of the Circle gesture.  Any other
    // input brings the interface back, exactly as the old HUD toggle did.
    void leave_labels() {
        if (mode_ == UiMode::LabelsHidden) mode_ = UiMode::Normal;
    }

    // Enter the screensaver directly (idle timer / tests).
    void enter(double now) {
        restore_ = mode_ == UiMode::Screensaver ? restore_ : mode_;
        mode_ = UiMode::Screensaver;
        entered_at_ = now;
        ready_at_ = now + kGraceSeconds;
        prev_analog_ = false;
        awaiting_release_ = false;
    }

    // Call once per frame.  Returns true when this frame's input must be
    // swallowed (so it cannot reach the normal handlers).
    bool consume(const SaverInput &in, double now) {
        if (mode_ == UiMode::Screensaver) {
            if (now < ready_at_) {
                prev_analog_ = in.analog_high;
                return true;
            }
            const bool analog_edge = in.analog_high && !prev_analog_;
            prev_analog_ = in.analog_high;
            if (in.pressed || in.mouse_click || analog_edge) {
                mode_ = restore_;
                awaiting_release_ = true;
                released_at_ = 0;
                prev_analog_ = true;
            }
            return true;
        }
        if (!awaiting_release_) return false;
        // Swallow every frame until the buttons are up, then 200 ms more.
        if (in.held || in.analog_high) {
            released_at_ = 0;
            return true;
        }
        if (released_at_ <= 0.0) released_at_ = now;
        if (now - released_at_ < kSwallowSeconds) return true;
        awaiting_release_ = false;
        released_at_ = 0;
        return false;
    }

    void tick(double now, double dt) {
        (void)now;
        const float target = mode_ == UiMode::Screensaver ? 1.0f : 0.0f;
        const float omega = reduced_motion_ ? 30.0f
                                            : (target > 0.5f ? 5.4f : 12.0f);
        progress_.step(target, static_cast<float>(dt), omega);
    }

    float progress() const { return progress_.value; }
    float chrome_alpha() const { return 1.0f - progress_.value; }
    float entered_seconds(double now) const {
        return static_cast<float>(now - entered_at_);
    }

    bool reduced_motion() const { return reduced_motion_; }
    void set_reduced_motion(bool value) { reduced_motion_ = value; }

    // Per-element stagger: 0..1 for element `index`, in progress space.  A
    // reversal mid-animation simply walks these back down.
    float content_alpha(int index) const {
        const float p = progress_.value;
        if (reduced_motion_) return p;
        const float start = 0.30f + 0.075f * static_cast<float>(index);
        const float raw = (p - start) / 0.16f;
        const float t = raw < 0.0f ? 0.0f : (raw > 1.0f ? 1.0f : raw);
        return t * t * (3.0f - 2.0f * t);
    }

    void reset_for_test() { *this = SaverState{}; }

    // Critically damped spring, integrated exactly so a 30 fps frame or a
    // 144 fps frame both settle without overshoot.
    struct Spring {
        float value = 0.0f;
        float velocity = 0.0f;
        void step(float target, float dt, float omega) {
            if (dt <= 0.0f) return;
            const float x0 = value - target;
            const float v0 = velocity;
            const float e = std::exp(-omega * dt);
            value = target + (x0 + (v0 + omega * x0) * dt) * e;
            velocity = (v0 - omega * (v0 + omega * x0) * dt) * e;
            if (std::fabs(value - target) < 1.0e-4f && std::fabs(velocity) < 1.0e-3f) {
                value = target;
                velocity = 0.0f;
            }
            if (value < -0.05f) { value = -0.05f; velocity = 0.0f; }
            if (value > 1.05f) { value = 1.05f; velocity = 0.0f; }
        }
    };

private:
    UiMode mode_ = UiMode::Normal;
    UiMode restore_ = UiMode::LabelsHidden;
    Spring progress_;
    double entered_at_ = -1.0e9;
    double ready_at_ = 0.0;
    bool awaiting_release_ = false;
    double released_at_ = 0.0;
    bool prev_analog_ = false;
    bool reduced_motion_ = false;
};

}  // namespace nimbus

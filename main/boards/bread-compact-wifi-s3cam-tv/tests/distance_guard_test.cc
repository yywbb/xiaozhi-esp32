#include <cassert>
#include <cstdio>
#include <limits>

#include "../distance_guard.h"

using namespace tv;

static Faces Face(int width) { return {1, width, false}; }

static Feedback Tick(DistanceGuard& guard, int64_t now, Faces faces) {
    return guard.Update(now, faces, [](int) {
        assert(false && "unexpected calibration write");
        return false;
    });
}

static void TestSelection() {
    Faces faces;
    faces.Add(1, 1, 50, 50, .54f);
    faces.Add(5, 5, 120, 30, std::numeric_limits<float>::quiet_NaN());
    faces.Add(5, 3, 5, 10, .99f);
    faces.Add(30, 10, 100, 250, .99f);
    assert(faces.count == 0);
    faces.Add(50, 10, 90, 60, .9f);
    faces.Add(100, 15, 130, 70, .95f);
    assert(faces.count == 2 && faces.width == 40 && !faces.cropped);
    faces.Add(0, 0, 90, 110, .9f);
    assert(faces.cropped && faces.width == 90);
}

static void TestCalibration() {
    DistanceGuard guard(999);
    assert(Tick(guard, 0, Face(160)).state == State::Setup);
    guard.Calibrate(0);
    assert(Tick(guard, 4999, Face(150)).state == State::Countdown);
    assert(Tick(guard, 5000, {2, 30}).state == State::OneFaceOnly);
    assert(Tick(guard, 5500, {1, 80, true}).state == State::Measuring);
    assert(Tick(guard, 6000, Face(11)).state == State::Measuring);
    int writes = 0;
    int now = 6500;
    Feedback result{};
    for (auto width : {40, 41, 39, 70, 40, 40, 20}) {
        result = guard.Update(now, Face(width), [&](int value) {
            ++writes;
            assert(value == 40);
            return true;
        });
        assert(!result.speak);
        now += 500;
    }
    assert(writes == 1 && guard.Reference() == 40 && !guard.Calibrating());
    assert(result.state == State::Saved);
    assert(Tick(guard, now + 2500, Face(39)).state == State::Normal);
    DistanceGuard reboot(guard.Reference());
    assert(Tick(reboot, 0, {}).state == State::NoFace);

    reboot.Calibrate(0);
    for (int t = 5000; t < 17000; t += 500) {
        assert(!Tick(reboot, t, Face((t / 500) % 2 ? 60 : 90)).speak);
    }
    assert(Tick(reboot, 17000, {}).state == State::Retry && reboot.Reference() == 40);
    reboot.Calibrate(20000);
    for (int t = 25000; t <= 28000; t += 500) {
        result = reboot.Update(t, Face(55), [](int) { return false; });
    }
    assert(result.state == State::SaveFailed && reboot.Reference() == 40);
    reboot.Calibrate(30000);
    for (int t = 35000; t < 37500; t += 100) {
        Tick(reboot, t, (t % 1000 == 0) ? Faces{} : Face(60));
    }
    assert(Tick(reboot, 42000, Face(60)).state == State::HoldStill);
    assert(Tick(reboot, 47000, {}).state == State::Retry);
}

static void TestDistance() {
    DistanceGuard guard(50);
    for (int t = 0; t < 3000; t += 500) {
        auto feedback = Tick(guard, t, Face(55));
        assert(!feedback.speak && feedback.state == State::Approaching);
    }
    assert(Tick(guard, 3000, Face(50)).state == State::Normal);
    assert(Tick(guard, 3500, Face(53)).state == State::Normal);
    for (int t = 4000; t < 7000; t += 500) {
        assert(!Tick(guard, t, Face(54)).speak);
    }
    auto first = Tick(guard, 7000, Face(54));
    assert(first.speak && first.state == State::TooClose);
    assert(!Tick(guard, 7500, {}).speak);
    assert(Tick(guard, 8000, Face(53)).state == State::TooClose);
    assert(Tick(guard, 8500, Face(50)).state == State::TooClose);
    assert(Tick(guard, 9000, Face(53)).state == State::TooClose);
    for (int t = 9500; t < 11000; t += 500) {
        assert(Tick(guard, t, Face(50)).state == State::TooClose);
    }
    assert(Tick(guard, 11000, Face(50)).state == State::Normal);
    for (int t = 11500; t < 32000; t += 500) {
        assert(!Tick(guard, t, Face(80)).speak);
    }
    assert(Tick(guard, 32000, Face(80)).speak);
    assert(Tick(guard, 32500, {}).state == State::NoFace);
    assert(Tick(guard, 34500, Face(80)).state == State::Approaching);
    assert(Tick(guard, 60000, Face(80)).state == State::Approaching);
    guard.Calibrate(60500);
    assert(!Tick(guard, 63000, Face(80)).speak);
}

static void TestSmallFaceJitter() {
    DistanceGuard small(12);
    for (int t = 0; t < 5000; t += 500) {
        assert(Tick(small, t, Face(13)).state == State::Normal);
    }
    DistanceGuard guard(20);
    for (int t = 0; t <= 3000; t += 500) {
        Tick(guard, t, Face(24));
    }
    Feedback result{};
    for (int t = 3500; t <= 6500; t += 500) {
        result = Tick(guard, t, Face(t % 1000 ? 20 : 21));
    }
    assert(result.state == State::Normal);
}

int main() {
    TestSelection();
    TestCalibration();
    TestDistance();
    TestSmallFaceJitter();
    puts("TV guard scenarios passed");
}

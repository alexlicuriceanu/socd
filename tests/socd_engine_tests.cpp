#include "core/bhop_engine.hpp"
#include "core/config.hpp"
#include "core/counter_strafe_engine.hpp"
#include "core/socd_engine.hpp"

#include <cstdlib>
#include <filesystem>
#include <initializer_list>
#include <iostream>
#include <string_view>

namespace {

int g_failures = 0;

void fail(std::string_view testName, std::string_view detail, int line) {
    std::cerr << "[FAIL] " << testName << " (line " << line << "): " << detail << "\n";
    ++g_failures;
}

#define EXPECT_TRUE(testName, cond)                                  \
    do {                                                             \
        if (!(cond)) {                                               \
            fail(testName, "Expected true: " #cond, __LINE__);       \
            return;                                                  \
        }                                                            \
    } while (false)

#define EXPECT_FALSE(testName, cond)                                 \
    do {                                                             \
        if ((cond)) {                                                \
            fail(testName, "Expected false: " #cond, __LINE__);      \
            return;                                                  \
        }                                                            \
    } while (false)

#define EXPECT_EQ(testName, actual, expected)                        \
    do {                                                             \
        if (!((actual) == (expected))) {                             \
            fail(testName, "Mismatch: " #actual " != " #expected, __LINE__); \
            return;                                                  \
        }                                                            \
    } while (false)

bool expectProcessResult(
    std::string_view testName,
    const socd::ProcessResult& res,
    bool expectedSuppress,
    std::initializer_list<socd::KeyEvent> expectedEvents,
    int line
) {
    if (res.suppressOriginal != expectedSuppress) {
        fail(testName, "suppressOriginal mismatch", line);
        return false;
    }
    if (res.count != expectedEvents.size()) {
        fail(testName, "event count mismatch", line);
        return false;
    }
    std::size_t idx = 0;
    for (const socd::KeyEvent& ev : expectedEvents) {
        if (!(res.events[idx] == ev)) {
            fail(testName, "event value mismatch", line);
            return false;
        }
        ++idx;
    }
    return true;
}

#define EXPECT_RESULT(testName, res, suppress, ...) \
    do {                                            \
        if (!expectProcessResult(testName, res, suppress, __VA_ARGS__, __LINE__)) { \
            return;                                 \
        }                                           \
    } while (false)

void testPairConfigurationAndUnmanagedKeys() {
    constexpr std::string_view name = "PairConfigurationAndUnmanagedKeys";
    socd::SocdEngine engine;

    EXPECT_EQ(name, engine.pairCount(), static_cast<std::size_t>(2));
    EXPECT_EQ(name, engine.getPair(0), (socd::KeyPair{socd::kVkA, socd::kVkD}));
    EXPECT_EQ(name, engine.getPair(1), (socd::KeyPair{socd::kVkW, socd::kVkS}));

    // Reject duplicate, zero, or identical-key pairs.
    EXPECT_FALSE(name, engine.addPair(socd::KeyPair{socd::kVkA, 0x45}));
    EXPECT_FALSE(name, engine.addPair(socd::KeyPair{0x45, 0x45}));
    EXPECT_FALSE(name, engine.addPair(socd::KeyPair{0, 0x45}));

    // Accept a custom pair (e.g., Left/Right arrows 0x25 / 0x27).
    EXPECT_TRUE(name, engine.addPair(socd::KeyPair{0x25, 0x27}));
    EXPECT_EQ(name, engine.pairCount(), static_cast<std::size_t>(3));

    // Unmanaged key (Space = 0x20) passes through untouched.
    EXPECT_RESULT(name, engine.processKeyEvent(0x20, true), false, {});
    EXPECT_RESULT(name, engine.processKeyEvent(0x20, false), false, {});
    EXPECT_FALSE(name, engine.isPhysicallyDown(0x20));
    EXPECT_FALSE(name, engine.isLogicallyDown(0x20));
}

void testLastInputPriority() {
    constexpr std::string_view name = "LastInputPriority";
    socd::SocdEngine engine(socd::SocdMode::LastInputPriority);

    // Press A: normal pass-through.
    EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkA, true), false, {});
    EXPECT_TRUE(name, engine.isPhysicallyDown(socd::kVkA));
    EXPECT_TRUE(name, engine.isLogicallyDown(socd::kVkA));

    // Press D while A held: suppress D, emit A up then D down.
    EXPECT_RESULT(
        name,
        engine.processKeyEvent(socd::kVkD, true),
        true,
        {{socd::kVkA, false}, {socd::kVkD, true}}
    );
    EXPECT_TRUE(name, engine.isPhysicallyDown(socd::kVkA));
    EXPECT_FALSE(name, engine.isLogicallyDown(socd::kVkA));
    EXPECT_TRUE(name, engine.isPhysicallyDown(socd::kVkD));
    EXPECT_TRUE(name, engine.isLogicallyDown(socd::kVkD));

    // Release D while A still held: suppress D up, emit D up then re-assert A down.
    EXPECT_RESULT(
        name,
        engine.processKeyEvent(socd::kVkD, false),
        true,
        {{socd::kVkD, false}, {socd::kVkA, true}}
    );
    EXPECT_TRUE(name, engine.isPhysicallyDown(socd::kVkA));
    EXPECT_TRUE(name, engine.isLogicallyDown(socd::kVkA));
    EXPECT_FALSE(name, engine.isPhysicallyDown(socd::kVkD));
    EXPECT_FALSE(name, engine.isLogicallyDown(socd::kVkD));

    // Press D again, then release overridden A: redundant A up is suppressed, D stays active.
    EXPECT_RESULT(
        name,
        engine.processKeyEvent(socd::kVkD, true),
        true,
        {{socd::kVkA, false}, {socd::kVkD, true}}
    );
    EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkA, false), true, {});
    EXPECT_FALSE(name, engine.isPhysicallyDown(socd::kVkA));
    EXPECT_FALSE(name, engine.isLogicallyDown(socd::kVkA));
    EXPECT_TRUE(name, engine.isPhysicallyDown(socd::kVkD));
    EXPECT_TRUE(name, engine.isLogicallyDown(socd::kVkD));

    // Release D alone: normal pass-through.
    EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkD, false), false, {});
    EXPECT_FALSE(name, engine.isPhysicallyDown(socd::kVkD));
    EXPECT_FALSE(name, engine.isLogicallyDown(socd::kVkD));
}

void testNeutralMode() {
    constexpr std::string_view name = "NeutralMode";
    socd::SocdEngine engine(socd::SocdMode::Neutral);

    // Press A: pass-through.
    EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkA, true), false, {});

    // Press D while A held: suppress D, emit A up; both logically inactive.
    EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkD, true), true, {{socd::kVkA, false}});
    EXPECT_TRUE(name, engine.isPhysicallyDown(socd::kVkA));
    EXPECT_TRUE(name, engine.isPhysicallyDown(socd::kVkD));
    EXPECT_FALSE(name, engine.isLogicallyDown(socd::kVkA));
    EXPECT_FALSE(name, engine.isLogicallyDown(socd::kVkD));

    // Release D while A held: re-assert A.
    EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkD, false), true, {{socd::kVkA, true}});
    EXPECT_TRUE(name, engine.isLogicallyDown(socd::kVkA));
    EXPECT_FALSE(name, engine.isLogicallyDown(socd::kVkD));

    // Press D again -> neutral; then release A -> re-assert D.
    EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkD, true), true, {{socd::kVkA, false}});
    EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkA, false), true, {{socd::kVkD, true}});
    EXPECT_FALSE(name, engine.isPhysicallyDown(socd::kVkA));
    EXPECT_FALSE(name, engine.isLogicallyDown(socd::kVkA));
    EXPECT_TRUE(name, engine.isPhysicallyDown(socd::kVkD));
    EXPECT_TRUE(name, engine.isLogicallyDown(socd::kVkD));

    // Release D alone: pass-through.
    EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkD, false), false, {});
    EXPECT_FALSE(name, engine.isLogicallyDown(socd::kVkD));
}

void testFirstInputPriority() {
    constexpr std::string_view name = "FirstInputPriority";
    socd::SocdEngine engine(socd::SocdMode::FirstInputPriority);

    // Press A: pass-through.
    EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkA, true), false, {});

    // Press D while A held: ignored logically, original suppressed.
    EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkD, true), true, {});
    EXPECT_TRUE(name, engine.isPhysicallyDown(socd::kVkA));
    EXPECT_TRUE(name, engine.isLogicallyDown(socd::kVkA));
    EXPECT_TRUE(name, engine.isPhysicallyDown(socd::kVkD));
    EXPECT_FALSE(name, engine.isLogicallyDown(socd::kVkD));

    // Release D while A still held: suppress redundant D up, A remains active.
    EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkD, false), true, {});
    EXPECT_TRUE(name, engine.isLogicallyDown(socd::kVkA));
    EXPECT_FALSE(name, engine.isPhysicallyDown(socd::kVkD));

    // Press D again, then release A: A goes up and still-held D takes over.
    EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkD, true), true, {});
    EXPECT_RESULT(
        name,
        engine.processKeyEvent(socd::kVkA, false),
        true,
        {{socd::kVkA, false}, {socd::kVkD, true}}
    );
    EXPECT_FALSE(name, engine.isPhysicallyDown(socd::kVkA));
    EXPECT_FALSE(name, engine.isLogicallyDown(socd::kVkA));
    EXPECT_TRUE(name, engine.isPhysicallyDown(socd::kVkD));
    EXPECT_TRUE(name, engine.isLogicallyDown(socd::kVkD));

    // Release D: pass-through.
    EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkD, false), false, {});
}

void testAutoRepeatSuppression() {
    constexpr std::string_view name = "AutoRepeatSuppression";

    // LIP: overridden A auto-repeat must be suppressed and must not steal priority from D.
    {
        socd::SocdEngine engine(socd::SocdMode::LastInputPriority);
        EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkA, true), false, {});
        // Normal repeat on active key passes through.
        EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkA, true), false, {});

        EXPECT_RESULT(
            name,
            engine.processKeyEvent(socd::kVkD, true),
            true,
            {{socd::kVkA, false}, {socd::kVkD, true}}
        );

        // Overridden A auto-repeat: suppressed, state unchanged.
        EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkA, true), true, {});
        EXPECT_FALSE(name, engine.isLogicallyDown(socd::kVkA));
        EXPECT_TRUE(name, engine.isLogicallyDown(socd::kVkD));

        // Active D auto-repeat: passes through.
        EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkD, true), false, {});
    }

    // Neutral: both keys neutralized -> auto-repeat on either is suppressed.
    {
        socd::SocdEngine engine(socd::SocdMode::Neutral);
        EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkW, true), false, {});
        EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkS, true), true, {{socd::kVkW, false}});

        EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkW, true), true, {});
        EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkS, true), true, {});
    }

    // FIP: ignored key auto-repeat is suppressed; winning key auto-repeat passes through.
    {
        socd::SocdEngine engine(socd::SocdMode::FirstInputPriority);
        EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkA, true), false, {});
        EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkD, true), true, {});

        EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkD, true), true, {});
        EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkA, true), false, {});
    }
}

void testSimultaneousOverlapsAcrossPairs() {
    constexpr std::string_view name = "SimultaneousOverlapsAcrossPairs";
    socd::SocdEngine engine(socd::SocdMode::LastInputPriority);

    // Hold W and A (diagonal movement).
    EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkW, true), false, {});
    EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkA, true), false, {});
    EXPECT_TRUE(name, engine.isLogicallyDown(socd::kVkW));
    EXPECT_TRUE(name, engine.isLogicallyDown(socd::kVkA));

    // Press D: only A/D pair is affected; W remains logically down.
    EXPECT_RESULT(
        name,
        engine.processKeyEvent(socd::kVkD, true),
        true,
        {{socd::kVkA, false}, {socd::kVkD, true}}
    );
    EXPECT_TRUE(name, engine.isLogicallyDown(socd::kVkW));
    EXPECT_FALSE(name, engine.isLogicallyDown(socd::kVkA));
    EXPECT_TRUE(name, engine.isLogicallyDown(socd::kVkD));

    // Press S: only W/S pair is affected; D remains logically down.
    EXPECT_RESULT(
        name,
        engine.processKeyEvent(socd::kVkS, true),
        true,
        {{socd::kVkW, false}, {socd::kVkS, true}}
    );
    EXPECT_FALSE(name, engine.isLogicallyDown(socd::kVkW));
    EXPECT_TRUE(name, engine.isLogicallyDown(socd::kVkS));
    EXPECT_TRUE(name, engine.isLogicallyDown(socd::kVkD));

    // Release D -> re-asserts A without affecting S.
    EXPECT_RESULT(
        name,
        engine.processKeyEvent(socd::kVkD, false),
        true,
        {{socd::kVkD, false}, {socd::kVkA, true}}
    );
    EXPECT_TRUE(name, engine.isLogicallyDown(socd::kVkA));
    EXPECT_TRUE(name, engine.isLogicallyDown(socd::kVkS));

    // Release S -> re-asserts W without affecting A.
    EXPECT_RESULT(
        name,
        engine.processKeyEvent(socd::kVkS, false),
        true,
        {{socd::kVkS, false}, {socd::kVkW, true}}
    );
    EXPECT_TRUE(name, engine.isLogicallyDown(socd::kVkW));
    EXPECT_TRUE(name, engine.isLogicallyDown(socd::kVkA));
}

void testResetCleanup() {
    constexpr std::string_view name = "ResetCleanup";
    socd::SocdEngine engine(socd::SocdMode::LastInputPriority);

    // Hold A, override with D, and hold W.
    EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkA, true), false, {});
    EXPECT_RESULT(
        name,
        engine.processKeyEvent(socd::kVkD, true),
        true,
        {{socd::kVkA, false}, {socd::kVkD, true}}
    );
    EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkW, true), false, {});

    // reset() must emit key-up only for logically active keys (D and W), not overridden A.
    const socd::ResetResult resetRes = engine.reset();
    EXPECT_EQ(name, resetRes.count, static_cast<std::size_t>(2));
    EXPECT_EQ(name, resetRes.events[0], (socd::KeyEvent{socd::kVkD, false}));
    EXPECT_EQ(name, resetRes.events[1], (socd::KeyEvent{socd::kVkW, false}));

    // All physical and logical states are cleared.
    EXPECT_FALSE(name, engine.isPhysicallyDown(socd::kVkA));
    EXPECT_FALSE(name, engine.isLogicallyDown(socd::kVkA));
    EXPECT_FALSE(name, engine.isPhysicallyDown(socd::kVkD));
    EXPECT_FALSE(name, engine.isLogicallyDown(socd::kVkD));
    EXPECT_FALSE(name, engine.isPhysicallyDown(socd::kVkW));
    EXPECT_FALSE(name, engine.isLogicallyDown(socd::kVkW));

    // Second reset is a no-op.
    const socd::ResetResult secondReset = engine.reset();
    EXPECT_TRUE(name, secondReset.empty());

    // Physical release of previously held key after reset passes through safely.
    EXPECT_RESULT(name, engine.processKeyEvent(socd::kVkD, false), false, {});
}

void testConfigActivationDelayPersistence() {
    constexpr std::string_view name = "ConfigActivationDelayPersistence";

    // Default values must be (10, 70).
    socd::AppConfig defaults{};
    EXPECT_EQ(name, defaults.activationDelayMinMs, static_cast<std::uint32_t>(10));
    EXPECT_EQ(name, defaults.activationDelayMaxMs, static_cast<std::uint32_t>(70));

    const std::filesystem::path tempPath = std::filesystem::temp_directory_path() / "socd_test_config.json";
    std::error_code ec;
    std::filesystem::remove(tempPath, ec);

    // Custom values round-trip cleanly.
    socd::AppConfig custom{};
    custom.activationDelayMinMs = 25;
    custom.activationDelayMaxMs = 95;
    custom.releaseDelayMinMs = 3;
    custom.releaseDelayMaxMs = 18;
    custom.counterStrafe.enabled = true;
    custom.counterStrafe.horizontalOnly = false;
    custom.counterStrafe.minHoldMs = 120;
    custom.counterStrafe.fullSpeedHoldMs = 320;
    custom.counterStrafe.tapMinMs = 45;
    custom.counterStrafe.tapMaxMs = 115;
    custom.counterStrafe.jitterMs = 10;
    custom.counterStrafe.transitionDelayMinMs = 8;
    custom.counterStrafe.transitionDelayMaxMs = 28;
    custom.counterStrafe.minHoldJitterMs = 12;
    custom.counterStrafe.jumpSuppressMs = 650;
    custom.bhop.enabled = true;
    custom.bhop.useMouseWheel = false;
    custom.bhop.triggerKey = socd::kVkSpace;
    custom.bhop.airWaitMs = 600;
    custom.bhop.burstCount = 10;
    custom.bhop.burstStepMs = 18;
    custom.bhop.jitterMs = 2;
    custom.bhop.pulseHoldMs = 10;
    EXPECT_TRUE(name, socd::saveConfig(tempPath, custom));

    const socd::AppConfig loaded = socd::loadConfig(tempPath);
    EXPECT_EQ(name, loaded.activationDelayMinMs, static_cast<std::uint32_t>(25));
    EXPECT_EQ(name, loaded.activationDelayMaxMs, static_cast<std::uint32_t>(95));
    EXPECT_EQ(name, loaded.releaseDelayMinMs, static_cast<std::uint32_t>(3));
    EXPECT_EQ(name, loaded.releaseDelayMaxMs, static_cast<std::uint32_t>(18));
    EXPECT_EQ(name, loaded.counterStrafe, custom.counterStrafe);
    EXPECT_EQ(name, loaded.bhop, custom.bhop);

    std::filesystem::remove(tempPath, ec);
}

void testCounterStrafeEngine() {
    constexpr std::string_view name = "CounterStrafeEngine";
    socd::CounterStrafeEngine cs;
    socd::CounterStrafeConfig cfg{};
    cfg.enabled = true;
    cfg.horizontalOnly = true;
    cfg.minHoldMs = 100;
    cfg.fullSpeedHoldMs = 300;
    cfg.tapMinMs = 40;
    cfg.tapMaxMs = 100;
    cfg.jitterMs = 0;
    cfg.transitionDelayMinMs = 0;
    cfg.transitionDelayMaxMs = 0;
    cfg.minHoldJitterMs = 0;
    cfg.jumpSuppressMs = 700;
    cs.setConfig(cfg);

    // 1. Short tap (< minHoldMs) does not trigger counter-strafe.
    auto r1 = cs.processKeyEvent(socd::kVkA, true, 1'000'000);
    EXPECT_TRUE(name, r1.empty());
    auto r2 = cs.processKeyEvent(socd::kVkA, false, 1'050'000); // 50ms hold
    EXPECT_TRUE(name, r2.empty());
    EXPECT_FALSE(name, cs.isTapActive(socd::kVkD));

    // 2. Full-speed hold (>= 300ms) triggers opposing tap of tapMaxMs (100ms).
    (void)cs.processKeyEvent(socd::kVkA, true, 2'000'000);
    auto r3 = cs.processKeyEvent(socd::kVkA, false, 2'350'000); // 350ms hold
    EXPECT_TRUE(name, r3.suppressOriginal);
    EXPECT_EQ(name, r3.count, static_cast<std::size_t>(2));
    EXPECT_EQ(name, r3.events[0], (socd::KeyEvent{socd::kVkA, false}));
    EXPECT_EQ(name, r3.events[1], (socd::KeyEvent{socd::kVkD, true}));
    EXPECT_TRUE(name, cs.isTapActive(socd::kVkD));
    EXPECT_EQ(name, cs.nextTapDeadlineUs(), static_cast<std::int64_t>(2'450'000));

    // Poll before deadline: nothing expired.
    auto p1 = cs.pollExpiredTaps(2'449'000);
    EXPECT_TRUE(name, p1.empty());
    EXPECT_TRUE(name, cs.isTapActive(socd::kVkD));

    // Poll at deadline: emits D key-up.
    auto p2 = cs.pollExpiredTaps(2'450'000);
    EXPECT_EQ(name, p2.count, static_cast<std::size_t>(1));
    EXPECT_EQ(name, p2.events[0], (socd::KeyEvent{socd::kVkD, false}));
    EXPECT_FALSE(name, cs.isTapActive(socd::kVkD));

    // 3. Manual press of A during active D tap cancels D immediately.
    (void)cs.processKeyEvent(socd::kVkA, true, 3'000'000);
    (void)cs.processKeyEvent(socd::kVkA, false, 3'300'000);
    EXPECT_TRUE(name, cs.isTapActive(socd::kVkD));
    auto rCancel = cs.processKeyEvent(socd::kVkA, true, 3'320'000);
    EXPECT_EQ(name, rCancel.count, static_cast<std::size_t>(1));
    EXPECT_EQ(name, rCancel.events[0], (socd::KeyEvent{socd::kVkD, false}));
    EXPECT_FALSE(name, cs.isTapActive(socd::kVkD));
    (void)cs.processKeyEvent(socd::kVkA, false, 3'340'000); // short hold, no tap

    // 4. Horizontal-only ignores W/S pair.
    (void)cs.processKeyEvent(socd::kVkW, true, 4'000'000);
    auto rW = cs.processKeyEvent(socd::kVkW, false, 4'400'000);
    EXPECT_TRUE(name, rW.empty());

    // 5. Modifier suppression (Shift held) skips counter-strafe.
    (void)cs.processKeyEvent(socd::kVkLShift, true, 5'000'000);
    (void)cs.processKeyEvent(socd::kVkA, true, 5'010'000);
    auto rShift = cs.processKeyEvent(socd::kVkA, false, 5'400'000);
    EXPECT_TRUE(name, rShift.empty());
    (void)cs.processKeyEvent(socd::kVkLShift, false, 5'410'000);

    // 6. Jump suppression skips counter-strafe within jumpSuppressMs.
    (void)cs.processKeyEvent(socd::kVkSpace, true, 6'000'000);
    (void)cs.processKeyEvent(socd::kVkSpace, false, 6'020'000);
    (void)cs.processKeyEvent(socd::kVkA, true, 6'050'000);
    auto rJump = cs.processKeyEvent(socd::kVkA, false, 6'400'000); // 400ms after jump (< 700ms)
    EXPECT_TRUE(name, rJump.empty());

    // 7. reset() releases any active synthetic tap cleanly.
    (void)cs.processKeyEvent(socd::kVkA, true, 8'000'000);
    (void)cs.processKeyEvent(socd::kVkA, false, 8'350'000);
    EXPECT_TRUE(name, cs.isTapActive(socd::kVkD));
    auto rReset = cs.reset();
    EXPECT_EQ(name, rReset.count, static_cast<std::size_t>(1));
    EXPECT_EQ(name, rReset.events[0], (socd::KeyEvent{socd::kVkD, false}));
    EXPECT_FALSE(name, cs.isTapActive(socd::kVkD));

    // 8. Humanized transition delay: releases A immediately, delays D down, then releases D.
    cfg.transitionDelayMinMs = 10;
    cfg.transitionDelayMaxMs = 30;
    cfg.minHoldJitterMs = 15;
    cs.setConfig(cfg);

    (void)cs.processKeyEvent(socd::kVkA, true, 10'000'000);
    auto rDelayed = cs.processKeyEvent(socd::kVkA, false, 10'350'000, 0, 20, 0);
    EXPECT_TRUE(name, rDelayed.suppressOriginal);
    EXPECT_EQ(name, rDelayed.count, static_cast<std::size_t>(1));
    EXPECT_EQ(name, rDelayed.events[0], (socd::KeyEvent{socd::kVkA, false}));
    EXPECT_FALSE(name, cs.isTapActive(socd::kVkD));
    EXPECT_EQ(name, cs.nextTapDeadlineUs(), static_cast<std::int64_t>(10'370'000));

    // Poll before transition delay expires: nothing yet.
    EXPECT_TRUE(name, cs.pollExpiredTaps(10'369'000).empty());

    // Poll at transition delay (+20ms): emits D down and schedules D up at +100ms (10'470'000).
    auto pDown = cs.pollExpiredTaps(10'370'000);
    EXPECT_EQ(name, pDown.count, static_cast<std::size_t>(1));
    EXPECT_EQ(name, pDown.events[0], (socd::KeyEvent{socd::kVkD, true}));
    EXPECT_TRUE(name, cs.isTapActive(socd::kVkD));
    EXPECT_EQ(name, cs.nextTapDeadlineUs(), static_cast<std::int64_t>(10'470'000));

    // Poll at tap end: emits D up.
    auto pUp = cs.pollExpiredTaps(10'470'000);
    EXPECT_EQ(name, pUp.count, static_cast<std::size_t>(1));
    EXPECT_EQ(name, pUp.events[0], (socd::KeyEvent{socd::kVkD, false}));
    EXPECT_FALSE(name, cs.isTapActive(socd::kVkD));

    // 9. Physical key-down during pending transition cancels synthetic tap without stray key-up.
    (void)cs.processKeyEvent(socd::kVkA, true, 11'000'000);
    (void)cs.processKeyEvent(socd::kVkA, false, 11'350'000, 0, 20, 0);
    EXPECT_EQ(name, cs.nextTapDeadlineUs(), static_cast<std::int64_t>(11'370'000));
    auto rCancelPending = cs.processKeyEvent(socd::kVkD, true, 11'360'000);
    EXPECT_TRUE(name, rCancelPending.empty());
    EXPECT_EQ(name, cs.nextTapDeadlineUs(), static_cast<std::int64_t>(0));
    (void)cs.processKeyEvent(socd::kVkD, false, 11'380'000, 0, 20, 0);
    (void)cs.reset();

    // 10. minHoldJitterMs allows a 90ms hold to trigger when minHoldJitterMs = -15 (effective 85ms).
    (void)cs.processKeyEvent(socd::kVkA, true, 12'000'000);
    auto rJitterHold = cs.processKeyEvent(socd::kVkA, false, 12'090'000, 0, 10, -15);
    EXPECT_TRUE(name, rJitterHold.suppressOriginal);
    EXPECT_EQ(name, rJitterHold.count, static_cast<std::size_t>(1));
    (void)cs.reset();
}

void testBhopEngine() {
    constexpr std::string_view name = "BhopEngine";
    socd::BhopEngine bhop;
    socd::BhopConfig cfg{};
    cfg.enabled = true;
    cfg.triggerKey = socd::kVkSpace;
    cfg.airWaitMs = 620;
    cfg.burstCount = 3;
    cfg.burstStepMs = 20;
    cfg.jitterMs = 0;
    cfg.pulseHoldMs = 10;
    bhop.setConfig(cfg);

    // 1. Initial Space press emits Space down; releases at +10ms, burst starts at +620ms.
    auto r1 = bhop.processKeyEvent(socd::kVkSpace, true, 1'000'000);
    EXPECT_TRUE(name, r1.suppressOriginal);
    EXPECT_EQ(name, r1.count, static_cast<std::size_t>(1));
    EXPECT_EQ(name, r1.events[0], (socd::KeyEvent{socd::kVkSpace, true}));
    EXPECT_TRUE(name, bhop.isTriggerHeld());
    EXPECT_TRUE(name, bhop.isPulseActive());
    EXPECT_EQ(name, bhop.nextDeadlineUs(), static_cast<std::int64_t>(1'010'000));

    // OS auto-repeat while Space is held is suppressed.
    auto rRep = bhop.processKeyEvent(socd::kVkSpace, true, 1'005'000);
    EXPECT_TRUE(name, rRep.suppressOriginal);
    EXPECT_TRUE(name, rRep.empty());

    // 2. Release initial pulse at +10ms -> silent until +620ms (1'620'000).
    auto p1 = bhop.poll(1'010'000);
    EXPECT_EQ(name, p1.count, static_cast<std::size_t>(1));
    EXPECT_EQ(name, p1.events[0], (socd::KeyEvent{socd::kVkSpace, false}));
    EXPECT_FALSE(name, bhop.isPulseActive());
    EXPECT_EQ(name, bhop.nextDeadlineUs(), static_cast<std::int64_t>(1'620'000));

    // 3. Burst pulse 1 at 1'620'000 -> releases at 1'630'000, pulse 2 at 1'640'000.
    auto b1Down = bhop.poll(1'620'000);
    EXPECT_EQ(name, b1Down.events[0], (socd::KeyEvent{socd::kVkSpace, true}));
    auto b1Up = bhop.poll(1'630'000);
    EXPECT_EQ(name, b1Up.events[0], (socd::KeyEvent{socd::kVkSpace, false}));
    EXPECT_EQ(name, bhop.nextDeadlineUs(), static_cast<std::int64_t>(1'640'000));

    // Burst pulse 2 at 1'640'000 -> pulse 3 at 1'660'000.
    (void)bhop.poll(1'640'000);
    (void)bhop.poll(1'650'000);
    EXPECT_EQ(name, bhop.nextDeadlineUs(), static_cast<std::int64_t>(1'660'000));

    // Burst pulse 3 (final pulse in burst) at 1'660'000 -> midpoint is 1'640'000,
    // so next silent airWait ends at 1'640'000 + 620'000 = 2'260'000.
    (void)bhop.poll(1'660'000);
    (void)bhop.poll(1'670'000);
    EXPECT_EQ(name, bhop.nextDeadlineUs(), static_cast<std::int64_t>(2'260'000));

    // 4. Physical release cancels cleanly.
    auto rUp = bhop.processKeyEvent(socd::kVkSpace, false, 1'700'000);
    EXPECT_TRUE(name, rUp.suppressOriginal);
    EXPECT_TRUE(name, rUp.empty());
    EXPECT_FALSE(name, bhop.isTriggerHeld());
    EXPECT_EQ(name, bhop.nextDeadlineUs(), static_cast<std::int64_t>(0));

    // 5. reset() releases an active pulse cleanly.
    (void)bhop.processKeyEvent(socd::kVkSpace, true, 3'000'000);
    EXPECT_TRUE(name, bhop.isPulseActive());
    auto rReset = bhop.reset();
    EXPECT_EQ(name, rReset.count, static_cast<std::size_t>(1));
    EXPECT_EQ(name, rReset.events[0], (socd::KeyEvent{socd::kVkSpace, false}));
    EXPECT_FALSE(name, bhop.isTriggerHeld());
    EXPECT_FALSE(name, bhop.isPulseActive());
}

} // namespace

int main() {
    testPairConfigurationAndUnmanagedKeys();
    testLastInputPriority();
    testNeutralMode();
    testFirstInputPriority();
    testAutoRepeatSuppression();
    testSimultaneousOverlapsAcrossPairs();
    testResetCleanup();
    testConfigActivationDelayPersistence();
    testCounterStrafeEngine();
    testBhopEngine();

    if (g_failures > 0) {
        std::cerr << g_failures << " test assertion(s) failed.\n";
        return EXIT_FAILURE;
    }

    std::cout << "All SOCD engine unit tests passed.\n";
    return EXIT_SUCCESS;
}


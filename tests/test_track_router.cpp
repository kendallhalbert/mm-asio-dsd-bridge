#include "plugin/dsd_pace.hpp"
#include "plugin/track_router.hpp"
#include "plugin/wasapi_devices.hpp"

#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>

using namespace mmb::plugin;

namespace {

constexpr std::int64_t kT = 10000;

std::optional<std::string> Next(const char* path) {
    return std::string(path);
}

}  // namespace

TEST_CASE("a notification that arrives before Open routes the track", "[router]") {
    TrackRouter router;
    CHECK(router.Notify(R"(C:\Album\01.dsf)", Next(R"(C:\Album\02.dsf)"), kT) == TrackNotice::Queued);
    const std::optional<OpenDecision> decision = router.PollOpen(kT + 15);
    REQUIRE(decision);
    CHECK(decision->mode == RouteMode::Dsd);
    CHECK(decision->source == RouteSource::Notified);
    CHECK(decision->path == R"(C:\Album\01.dsf)");
    CHECK(decision->waited_ms == 0);
    CHECK(decision->signal_age_ms == 15);
    CHECK(router.route_source() == RouteSource::Notified);
}

TEST_CASE("Open waits for the addon, and a notification during the wait is used", "[router]") {
    TrackRouter router;
    router.NoteAddon();
    CHECK_FALSE(router.PollOpen(kT).has_value());

    CHECK(router.Notify(R"(C:\Album\01.flac)", Next(R"(C:\Album\02.dsf)"), kT + 20) == TrackNotice::Queued);
    const OpenDecision decision = router.FinishOpen(kT + 20);
    CHECK(decision.mode == RouteMode::Pcm);
    CHECK(decision.source == RouteSource::Notified);
    CHECK(decision.waited_ms == 20);
    CHECK(decision.path == R"(C:\Album\01.flac)");
}

TEST_CASE("after a track plays out, a silent addon predicts the announced next track", "[router]") {
    TrackRouter router;
    REQUIRE(router.Notify(R"(C:\A\01.flac)", Next(R"(C:\A\02.dsf)"), kT) == TrackNotice::Queued);
    REQUIRE(router.PollOpen(kT));
    router.CloseSession(true);

    CHECK_FALSE(router.PollOpen(kT + 100).has_value());
    const OpenDecision decision = router.FinishOpen(kT + 100 + kHandoffWaitMs);
    CHECK(decision.source == RouteSource::Predicted);
    CHECK(decision.mode == RouteMode::Dsd);
    CHECK(decision.path == R"(C:\A\02.dsf)");
    CHECK(decision.waited_ms == kHandoffWaitMs);
}

TEST_CASE("a drained track with no announced next predicts the same path", "[router]") {
    TrackRouter router;
    REQUIRE(router.Notify(R"(C:\A\last.flac)", std::nullopt, kT) == TrackNotice::Queued);
    REQUIRE(router.PollOpen(kT));
    router.CloseSession(true);

    REQUIRE_FALSE(router.PollOpen(kT + 50).has_value());
    const OpenDecision decision = router.FinishOpen(kT + 50 + kHandoffWaitMs);
    CHECK(decision.source == RouteSource::Predicted);
    CHECK(decision.path == R"(C:\A\last.flac)");
    CHECK(decision.mode == RouteMode::Pcm);
}

TEST_CASE("an empty next path is the same as no next path", "[router]") {
    TrackRouter router;
    REQUIRE(router.Notify(R"(C:\A\last.dsf)", std::string(""), kT) == TrackNotice::Queued);
    REQUIRE(router.PollOpen(kT));
    router.CloseSession(true);
    REQUIRE_FALSE(router.PollOpen(kT + 1).has_value());
    const OpenDecision decision = router.FinishOpen(kT + 1 + 10);
    CHECK(decision.path == R"(C:\A\last.dsf)");
    CHECK(decision.mode == RouteMode::Dsd);
}

TEST_CASE("a session closed early predicts the same track, not the announced next one", "[router]") {
    TrackRouter router;
    REQUIRE(router.Notify(R"(C:\A\01.dsf)", Next(R"(C:\A\02.dsf)"), kT) == TrackNotice::Queued);
    REQUIRE(router.PollOpen(kT));
    router.CloseSession(false);

    REQUIRE_FALSE(router.PollOpen(kT + 5).has_value());
    const OpenDecision decision = router.FinishOpen(kT + 5 + kHandoffWaitMs);
    CHECK(decision.source == RouteSource::Predicted);
    CHECK(decision.path == R"(C:\A\01.dsf)");
    CHECK(decision.mode == RouteMode::Dsd);
}

TEST_CASE("the first Open of a process predicts the same track", "[router]") {
    TrackRouter router;
    REQUIRE(router.Notify(R"(C:\A\01.dsf)", Next(R"(C:\A\02.dsf)"), kT) == TrackNotice::Queued);
    // Consumed by a session that never counted as drained: simulate the first
    // Open seeing a notification that was already consumed by a closed-early session.
    REQUIRE(router.PollOpen(kT));
    router.CloseSession(false);
    REQUIRE_FALSE(router.PollOpen(kT + 1).has_value());
    CHECK(router.FinishOpen(kT + 1 + 5).path == R"(C:\A\01.dsf)");
}

TEST_CASE("with no addon and no notification, Open is PCM immediately", "[router]") {
    TrackRouter router;
    const std::optional<OpenDecision> decision = router.PollOpen(kT);
    REQUIRE(decision);
    CHECK(decision->mode == RouteMode::Pcm);
    CHECK(decision->source == RouteSource::None);
    CHECK(decision->path.empty());
    CHECK(decision->waited_ms == 0);
    CHECK(router.route_source() == RouteSource::None);
    CHECK_FALSE(router.addon_connected());
}

TEST_CASE("a timeout with the addon connected and nothing ever sent is PCM, source none", "[router]") {
    TrackRouter router;
    router.NoteAddon();
    REQUIRE_FALSE(router.PollOpen(kT).has_value());
    const OpenDecision decision = router.FinishOpen(kT + kHandoffWaitMs);
    CHECK(decision.mode == RouteMode::Pcm);
    CHECK(decision.source == RouteSource::None);
    CHECK(decision.waited_ms == kHandoffWaitMs);
}

TEST_CASE("a repeated notification for the open track is absorbed and keeps the next path", "[router]") {
    TrackRouter router;
    REQUIRE(router.Notify(R"(C:\A\01.dsf)", Next(R"(C:\A\02.dsf)"), kT) == TrackNotice::Queued);
    REQUIRE(router.PollOpen(kT + 1));

    CHECK(router.Notify(R"(C:\A\01.dsf)", std::nullopt, kT + 30) == TrackNotice::Confirmed);
    CHECK(router.Notify(R"(c:\a\01.DSF)", std::nullopt, kT + 40) == TrackNotice::Confirmed);
    CHECK(router.session_path() == R"(C:\A\01.dsf)");
    CHECK(router.route_source() == RouteSource::Notified);
    CHECK(router.route_mode() == RouteMode::Dsd);

    // The absorbed notifications must not become a second Open of their own.
    router.CloseSession(true);
    REQUIRE_FALSE(router.PollOpen(kT + 50).has_value());
    const OpenDecision next = router.FinishOpen(kT + 50 + kHandoffWaitMs);
    CHECK(next.path == R"(C:\A\02.dsf)");
    CHECK(next.source == RouteSource::Predicted);
}

TEST_CASE("a late notification that names the predicted track confirms it", "[router]") {
    TrackRouter router;
    REQUIRE(router.Notify(R"(C:\A\01.flac)", Next(R"(C:\A\02.dsf)"), kT) == TrackNotice::Queued);
    REQUIRE(router.PollOpen(kT));
    router.CloseSession(true);
    REQUIRE_FALSE(router.PollOpen(kT + 10).has_value());
    REQUIRE(router.FinishOpen(kT + 10 + kHandoffWaitMs).source == RouteSource::Predicted);

    CHECK(router.Notify(R"(C:\A\02.dsf)", Next(R"(C:\A\03.flac)"), kT + 300) == TrackNotice::Confirmed);
    CHECK(router.route_source() == RouteSource::Notified);
    CHECK(router.session_path() == R"(C:\A\02.dsf)");
}

TEST_CASE("a late notification corrects a PCM guess into DSD and a DSD guess into PCM", "[router]") {
    TrackRouter pcm;
    REQUIRE(pcm.Notify(R"(C:\A\01.flac)", Next(R"(C:\A\02.flac)"), kT) == TrackNotice::Queued);
    REQUIRE(pcm.PollOpen(kT));
    pcm.CloseSession(true);
    REQUIRE_FALSE(pcm.PollOpen(kT + 1).has_value());
    REQUIRE(pcm.FinishOpen(kT + 1 + kHandoffWaitMs).mode == RouteMode::Pcm);

    const std::int64_t opened = kT + 1 + kHandoffWaitMs;
    CHECK(pcm.Notify(R"(C:\A\real.dsf)", std::nullopt, opened + 40) == TrackNotice::SwitchToDsd);
    CHECK(pcm.route_mode() == RouteMode::Dsd);
    CHECK(pcm.route_source() == RouteSource::Corrected);
    CHECK(pcm.session_path() == R"(C:\A\real.dsf)");

    TrackRouter dsd;
    REQUIRE(dsd.Notify(R"(C:\A\01.dsf)", Next(R"(C:\A\02.dsf)"), kT) == TrackNotice::Queued);
    REQUIRE(dsd.PollOpen(kT));
    dsd.CloseSession(true);
    REQUIRE_FALSE(dsd.PollOpen(kT + 1).has_value());
    REQUIRE(dsd.FinishOpen(kT + 1 + kHandoffWaitMs).mode == RouteMode::Dsd);
    CHECK(dsd.Notify(R"(C:\A\real.flac)", std::nullopt, kT + 1 + kHandoffWaitMs + 10) == TrackNotice::SwitchToPcm);
    CHECK(dsd.route_mode() == RouteMode::Pcm);
    CHECK(dsd.route_source() == RouteSource::Corrected);
}

TEST_CASE("a different path shortly after a notified Open corrects that route", "[router]") {
    TrackRouter router;
    // A stale notification is consumed by this Open, then the real one arrives.
    REQUIRE(router.Notify(R"(C:\A\stale.flac)", Next(R"(C:\A\other.flac)"), kT) == TrackNotice::Queued);
    const std::optional<OpenDecision> decision = router.PollOpen(kT + 5);
    REQUIRE(decision);
    REQUIRE(decision->source == RouteSource::Notified);
    REQUIRE(decision->mode == RouteMode::Pcm);

    CHECK(router.Notify(R"(C:\A\real.dsf)", std::nullopt, kT + 5 + kLateCorrectionMs) == TrackNotice::SwitchToDsd);
    CHECK(router.route_source() == RouteSource::Corrected);
    CHECK(router.session_path() == R"(C:\A\real.dsf)");
}

TEST_CASE("a different DSF path reopens the host", "[router]") {
    TrackRouter router;
    REQUIRE(router.Notify(R"(C:\A\01.dsf)", std::nullopt, kT) == TrackNotice::Queued);
    REQUIRE(router.PollOpen(kT));
    CHECK(router.Notify(R"(C:\A\02.dsf)", std::nullopt, kT + 100) == TrackNotice::SwitchToDsd);
    CHECK(router.session_path() == R"(C:\A\02.dsf)");
    CHECK(router.route_source() == RouteSource::Corrected);
}

TEST_CASE("a contradicting notification after the correction window waits for the next Open", "[router]") {
    TrackRouter router;
    REQUIRE(router.Notify(R"(C:\A\01.flac)", std::nullopt, kT) == TrackNotice::Queued);
    REQUIRE(router.PollOpen(kT));
    const std::int64_t late = kT + kLateCorrectionMs + 1;
    CHECK(router.Notify(R"(C:\A\02.dsf)", Next(R"(C:\A\03.flac)"), late) == TrackNotice::Queued);
    CHECK(router.session_path() == R"(C:\A\01.flac)");
    CHECK(router.route_mode() == RouteMode::Pcm);

    router.CloseSession(false);
    const std::optional<OpenDecision> next = router.PollOpen(late + 5);
    REQUIRE(next);
    CHECK(next->source == RouteSource::Notified);
    CHECK(next->path == R"(C:\A\02.dsf)");
    CHECK(next->mode == RouteMode::Dsd);
}

TEST_CASE("the DSF suffix matches in either case and nowhere else", "[router]") {
    CHECK(IsDsfPath(R"(C:\Album\01.dsf)"));
    CHECK(IsDsfPath(R"(C:\Album\01.DSF)"));
    CHECK(IsDsfPath(R"(C:\Album\01.DsF)"));
    CHECK_FALSE(IsDsfPath(R"(C:\Album\01.dsf.bak)"));
    CHECK_FALSE(IsDsfPath(R"(C:\Album\01.flac)"));
    CHECK_FALSE(IsDsfPath("dsf"));
    CHECK_FALSE(IsDsfPath(""));

    TrackRouter router;
    REQUIRE(router.Notify(R"(C:\Album\01.DSF)", std::nullopt, kT) == TrackNotice::Queued);
    const std::optional<OpenDecision> decision = router.PollOpen(kT);
    REQUIRE(decision);
    CHECK(decision->mode == RouteMode::Dsd);
}

TEST_CASE("closing when nothing is open does not invent a drained session", "[router]") {
    TrackRouter router;
    router.CloseSession(true);
    router.NoteAddon();
    REQUIRE_FALSE(router.PollOpen(kT).has_value());
    const OpenDecision decision = router.FinishOpen(kT + 1);
    CHECK(decision.source == RouteSource::None);
}

TEST_CASE("DSD pacing accepts one lead of audio and then waits for the DAC", "[pace]") {
    CHECK(LeadMs(-1) == 500);
    CHECK(LeadMs(0) == 500);
    CHECK(LeadMs(100) == 200);
    CHECK(LeadMs(800) == 800);
    CHECK(LeadMs(5000) == 2000);

    // 88,200 Hz, stereo, 24-bit: the DSD64 Open() format. 529,200 bytes per second.
    // Half a second of that is more than one offer, so the offer is capped.
    constexpr int kRate = 88200 * 2 * 3;
    CHECK(PaceCanWrite(0, 0, 500, 1000) == 500);
    CHECK(PaceCanWrite(0, 0, 500, kRate) == kMaxWriteBytes);
    CHECK(PaceCanWrite(500, 0, 500, kRate) == 0);
    // The DAC has moved 100 ms, so 100 ms more may be accepted.
    CHECK(PaceCanWrite(500, 100, 500, kRate) == 100 * kRate / 1000);
    // A large gap is capped so one Write stays modest.
    CHECK(PaceCanWrite(0, 100000, 500, kRate) == kMaxWriteBytes);
    CHECK(PaceCanWrite(0, 0, 500, 0) == 0);
}

TEST_CASE("ChooseDevice keeps a present id, uses the default for an empty one, and falls back", "[wasapi]") {
    const std::vector<WasapiEndpoint> devices = {
        {"{0.0.0.00000000}.{AAA}", "Speakers", true},
        {"{0.0.0.00000000}.{BBB}", "iFi", false},
    };
    const std::string stored = "{0.0.0.00000000}.{BBB}";

    const DeviceChoice present = ChooseDevice(stored, devices);
    CHECK(present.id == stored);
    CHECK_FALSE(present.fell_back);
    CHECK_FALSE(ChooseDevice("{0.0.0.00000000}.{bbb}", devices).fell_back);
    CHECK(stored == "{0.0.0.00000000}.{BBB}");

    const DeviceChoice empty = ChooseDevice("", devices);
    CHECK(empty.id.empty());
    CHECK_FALSE(empty.fell_back);

    const DeviceChoice missing = ChooseDevice("{0.0.0.00000000}.{GONE}", devices);
    CHECK(missing.id.empty());
    CHECK(missing.fell_back);
    // The stored text is the caller's. ChooseDevice only received a view of a temporary.
    const std::string gone = "{0.0.0.00000000}.{GONE}";
    CHECK(ChooseDevice(gone, devices).fell_back);
    CHECK(gone == "{0.0.0.00000000}.{GONE}");
}

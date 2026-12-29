// Prone: worldsmith by worldsmithh (GPL-3.0-or-later, with the attribution term in its NOTICE.md), from Zyder99's
// worldsmith-prone-firing edition, core/src/prone.rs and core/src/prone_lab.rs. Included inside class Trainer.
//
// On foot the game knows three stances (standing, crouching, prone) and has one script call that asks a ped's motion
// for any of them (0xD1E1C64DF6DEA04F: ped, stance, at once); its own scripts only ever ask for the first two. This
// asks for the third and leaves the rest to the game: its own way down, its own crawl, its own way up.
//
// Ported: the released flow of prone.rs `frame` with prone_lab's defaults (way down "Straight", way up "As it is
// now"): the press, the reasons it can't be asked for, the way down with its asks again and its give-up, the game's
// crouch turned into prone, the end by the game, the way up with its forced stand, the settle after it, and F3.
// Not ported: "Weapons while prone" (it writes into the game's code and needs the motion probe), the motion probe
// itself (prone_probe.rs: it reads where the game keeps the wanted stance, so "body down" here is the stance only),
// the lab and log recorders, the DualSense buttons and the controller chords.

static constexpr std::int32_t kStanding = 0, kCrouching = 1, kProne = 2;
// prone_lab.rs
static constexpr std::uint32_t kDownGiveUpMs = 3000;  // a finished straight lie-down took up to 1398 ms (lab 3)
static constexpr std::uint32_t kUpForceMs = 4000;     // an armed get-up finished on its own at 2902 ms (lab 3)
static constexpr std::uint32_t kUpSettleMs = 400;     // after the count leaves prone: a press 163 ms later was prone again
// prone.rs
static constexpr std::uint32_t kAskAgainAfterMs = 150;
static constexpr std::uint8_t kMostAsks = 4;

enum class PronePhase { Up, Down, Prone, Rising, Settle };
struct ProneState {
    PronePhase phase = PronePhase::Up;
    std::uint32_t since = 0, asked = 0;
    std::uint8_t asks = 0;
    bool yielded = false;         // the game began its own crouch on a straight ask: prone was asked from it
    bool upForced = false;
    std::uint32_t upSince = 0;
};
ProneState prone_{};
bool proneWant_ = false;          // WANT: the press asks for prone on (true) or off
bool proneKeyHeld_ = false;

static std::int32_t ProneStance(const Ref& ped) {  // GET_STANCE 0xC70D608404473FE8: the stance the ped is in now
    return shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("_GET_PED_COMPONENT_2C_VALUE_14"), ped.lo, ped.hi) & 0xFFFF;
}
static void ProneAsk(const Ref& ped, std::int32_t stance, bool atOnce) {  // SET_STANCE 0xD1E1C64DF6DEA04F
    shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("_0xD1E1C64DF6DEA04F"), ped.lo, ped.hi, stance, atOnce);
}
// Why prone cannot be asked for right now, if anything (prone.rs `blocked`).
const char* ProneBlocked(const Ctx& c) {
    if (NoclipOn()) return "noclip, fly or the free camera is on";
    if (c.inVehicle || !A::IS_PED_ON_FOOT(c.ped)) return "not on foot";
    if (A::IS_PED_DEAD_OR_DYING(c.ped, true)) return "dead or dying";
    if (A::IS_PED_RAGDOLL(c.ped)) return "knocked over";
    if (A::IS_PED_SWIMMING(c.ped)) return "swimming";
    if (A::IS_PED_FALLING(c.ped)) return "falling";
    return nullptr;
}
void ProneEnd(const char* toast) {
    proneWant_ = false;
    prone_ = ProneState{};
    if (toast && *toast) Notify(toast);
}
void ProneBeginStand(const Ctx& c, std::uint32_t now) {
    prone_.phase = PronePhase::Rising;
    prone_.upSince = now;
    prone_.upForced = false;
    ProneAsk(c.ped, kStanding, false);
    Log("prone: asked the game to stand");
}
// The press (F3, or the menu row): flips what is wanted (prone.rs `flip`).
void ProneFlip() { proneWant_ = !proneWant_; }
// Every frame (prone.rs `frame`).
void StepProne(Ctx& c) {
    const std::uint32_t now = c.nowMs;
    if (!proneWant_ && prone_.phase == PronePhase::Up) return;
    if (!Valid(c.ped)) return;
    const std::int32_t stance = ProneStance(c.ped);
    switch (prone_.phase) {
        case PronePhase::Up: {
            if (const char* why = ProneBlocked(c)) {
                Log(std::string("prone: not asked for: ") + why);
                ProneEnd("Prone: not possible right now");
                return;
            }
            if (stance == kProne) {  // already down: the press gets them up
                proneWant_ = false;
                ProneBeginStand(c, now);
                return;
            }
            ProneAsk(c.ped, kProne, false);  // the released way down: straight
            prone_.phase = PronePhase::Down;
            prone_.since = prone_.asked = now;
            prone_.asks = 1;
            prone_.yielded = false;
            Log("prone: asked the game for prone from stance " + std::to_string(stance));
            return;
        }
        case PronePhase::Down: {
            if (!proneWant_) { ProneBeginStand(c, now); return; }  // cancelled on the way down
            if (stance == kProne) {
                prone_.phase = PronePhase::Prone;
                Log("prone: the game took it after " + std::to_string(now - prone_.since) + " ms");
            } else if (stance == kCrouching && !prone_.yielded) {  // the game began a crouch: prone from it
                prone_.yielded = true;
                ProneAsk(c.ped, kProne, false);
                prone_.asked = now;
                prone_.asks = static_cast<std::uint8_t>(prone_.asks + 1);
            } else if (now - prone_.since > kDownGiveUpMs) {
                if (stance != kStanding) ProneAsk(c.ped, kStanding, false);
                ProneEnd("Prone: the game did not allow it here");
            } else if (prone_.asks < kMostAsks && now - prone_.asked > kAskAgainAfterMs && stance != kCrouching) {
                ProneAsk(c.ped, kProne, false);  // something else asked for another stance meanwhile: ask again
                prone_.asked = now;
                prone_.asks = static_cast<std::uint8_t>(prone_.asks + 1);
            }
            return;
        }
        case PronePhase::Prone: {
            if (!proneWant_) { ProneBeginStand(c, now); return; }
            if (stance != kProne) {
                Log("prone: the game ended it, stance now " + std::to_string(stance));
                ProneEnd("Prone ended by the game");
            }
            return;
        }
        case PronePhase::Rising: {
            if (ProneBlocked(c)) { ProneEnd(""); return; }
            if (stance != kProne) {
                prone_.phase = PronePhase::Settle;
                prone_.since = now;
                return;
            }
            if (!prone_.upForced && now - prone_.upSince >= kUpForceMs) {  // still prone: switch at once
                prone_.upForced = true;
                ProneAsk(c.ped, kStanding, true);
                Log("prone: still prone after asking to stand; asked again, to switch at once");
            }
            return;
        }
        case PronePhase::Settle: {
            if (ProneBlocked(c)) { ProneEnd(""); return; }
            if (now - prone_.since >= kUpSettleMs) {
                const bool again = proneWant_;
                ProneEnd("");
                proneWant_ = again;  // a press during the way up lies down again
            }
            return;
        }
    }
}

#pragma once
// K08 / R2-A-02：高风险认证的会话、代次与一次性句柄。
// 纯逻辑，不依赖 QtCore，便于复现“A 关闭 → B 打开 → A 迟回”。
#include <cstdint>
#include <string>

namespace auth_session {
using Generation = std::uint64_t;
using Token = std::uint64_t;

struct Identity {
    std::string name;
    std::string role;
    double score = 0.0;
    std::int64_t frameAtMs = 0; // 真正取到该帧的单调时刻，不能拿推理完成时刻代替
    bool valid = false;
};

struct Result {
    Generation generation = 0;
    bool ok = false;
    Identity identity;
};

class Authority {
public:
    static constexpr std::int64_t kTokenTtlMs = 5000;
    static constexpr std::int64_t kMaxFrameAgeMs = 3000;

    Generation open(const std::string& action, std::int64_t nowMs) {
        cancel();
        generation_ = nextGeneration();
        action_ = action;
        opened_ = true;
        (void)nowMs;
        return generation_;
    }

    // 关闭弹层：识别结果立即失效，但已签发、尚未消费的句柄仍可独立校验。
    void invalidate() {
        opened_ = false;
        action_.clear();
        result_ = {};
    }

    void cancel() {
        invalidate();
        token_ = 0;
        tokenAction_.clear();
        tokenMethod_.clear();
        tokenIdentity_ = {};
        tokenAt_ = 0;
    }

    bool opened() const { return opened_; }
    Generation generation() const { return opened_ ? generation_ : 0; }
    const std::string& action() const { return action_; }

    bool accept(Generation generation, const Result& result, std::int64_t nowMs) {
        if (!opened_ || generation != generation_ || !result.ok
            || result.generation != generation || !result.identity.valid) return false;
        if (result.identity.frameAtMs <= 0 || nowMs < result.identity.frameAtMs
            || nowMs - result.identity.frameAtMs > kMaxFrameAgeMs) return false;
        result_ = result;
        return true;
    }

    bool hasFreshIdentity(std::int64_t nowMs) const {
        return opened_ && result_.ok && result_.identity.frameAtMs > 0
            && nowMs >= result_.identity.frameAtMs
            && nowMs - result_.identity.frameAtMs <= kMaxFrameAgeMs;
    }

    std::int64_t identityRemainingMs(std::int64_t nowMs) const {
        if (!hasFreshIdentity(nowMs)) return 0;
        return kMaxFrameAgeMs - (nowMs - result_.identity.frameAtMs);
    }

    Token issue(const std::string& method, std::int64_t nowMs) {
        if (!opened_ || action_.empty()) return 0;
        if (method == "face") {
            if (!hasFreshIdentity(nowMs)) return 0;
        } else if (method != "password" && method != "password_override") {
            return 0;
        }
        // 密码路径按需求视为管理员操作；姓名/角色随句柄固定，供执行与审计使用。
        tokenIdentity_ = method == "face" ? result_.identity
            : Identity{std::string("密码操作员"), std::string("admin"), 1.0, nowMs, true};
        const std::string denied = canIssue(action_, tokenIdentity_, method);
        if (!denied.empty()) {
            tokenIdentity_ = {};
            return 0;
        }
        token_ = nextToken();
        tokenAction_ = action_;
        tokenMethod_ = method;
        tokenAt_ = nowMs;
        return token_;
    }

    bool consume(const std::string& action, Token token, std::int64_t nowMs,
                 std::string* method = nullptr, Identity* identity = nullptr,
                 std::string* denial = nullptr) {
        if (denial) denial->clear();
        if (token == 0 || token != token_) return false;
        if (action != tokenAction_) {
            if (denial) *denial = "授权句柄不属于当前操作";
            return false; // 跨动作不清原句柄，但必须给出可展示的原因
        }
        if (nowMs < tokenAt_ || nowMs - tokenAt_ > kTokenTtlMs) {
            cancel();
            return false;
        }
        // K16：句柄只证明“认证过”，动作白名单才证明“能执行此动作”。
        // 未知角色、缺失姓名或未知动作一律 fail-closed；拒绝也作废本次句柄。
        const std::string denied = authorize(action, tokenIdentity_, tokenMethod_);
        if (!denied.empty()) {
            if (denial) *denial = denied; // 作废前固定原因，界面与审计不会丢中文分类
            tokenIdentity_ = {};
            cancel();
            return false;
        }
        if (method) *method = tokenMethod_;
        if (identity) *identity = tokenIdentity_;
        tokenIdentity_ = {};
        cancel(); // 一次性：迟到结果与重复执行都不能复活授权
        return true;
    }

    static bool knownRole(const std::string& role) {
        return role == "admin" || role == "operator";
    }

    // K15/K16：需求方已确认的唯一动作→角色矩阵。控制动作与人员写动作分开，
    // 人员写句柄不能用于控制，控制句柄也不能进入人员库。
    static std::string authorize(const std::string& action, const Identity& identity,
                                 const std::string& method) {
        (void)method;
        if (!identity.valid || identity.name.empty()) return "认证身份缺失";
        if (!knownRole(identity.role)) return "人员角色缺失或未知，已拒绝";
        if (action == "selfcheck") return std::string(); // 管理员与运维均可
        if (action == "noClose_on" || action == "noClose_off" || action == "listing_on"
            || action == "listing_off" || action == "remoteTrip" || action == "faceEnroll"
            || action == "faceRemove" || action == "faceSetRole" || action == "faceExport") {
            if (identity.role == "admin") return std::string();
            return "仅管理员可执行此操作";
        }
        return "未知动作，已拒绝";
    }

    // AppCore 在人脸身份被接受后先做角色/动作预检，让 QML 显示中文原因，
    // 而不是等用户点“确认执行”才看到无解释的失败。真正执行仍必须 consume。
    static std::string canIssue(const std::string& action, const Identity& identity,
                                const std::string& method) {
        if (method == "face") {
            if (!identity.valid || identity.name.empty()) return "识别结果缺少身份信息，请重新认证";
            if (!knownRole(identity.role)) return "人员角色缺失或未知，已拒绝该操作";
        } else if (method != "password" && method != "password_override") {
            return "认证方式无效";
        }
        return authorize(action, identity, method);
    }

private:
    Generation nextGeneration() {
        ++generationSerial_;
        if (generationSerial_ == 0) ++generationSerial_;
        return generationSerial_;
    }
    Token nextToken() {
        ++tokenSerial_;
        if (tokenSerial_ == 0) ++tokenSerial_;
        return tokenSerial_;
    }
    Generation generationSerial_ = 0;
    Generation generation_ = 0;
    Token tokenSerial_ = 0;
    Token token_ = 0;
    std::string action_;
    std::string tokenAction_;
    std::string tokenMethod_;
    Identity tokenIdentity_{};
    Result result_{};
    std::int64_t tokenAt_ = 0;
    bool opened_ = false;
};
} // namespace auth_session

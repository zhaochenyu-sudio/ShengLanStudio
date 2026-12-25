#include "AiMixer.h"
#include <cmath>
#include <chrono>
#include <ctime>

namespace sl
{
    static double nowSec()
    {
        using namespace std::chrono;
        return duration<double>(steady_clock::now().time_since_epoch()).count();
    }

    static std::vector<double> read1D(const juce::var& v)
    {
        std::vector<double> out;
        if (auto* a = v.getArray())
            for (auto& x : *a) out.push_back((double)x);
        return out;
    }

    static std::vector<std::vector<double>> read2D(const juce::var& v, int expectedRows, int expectedCols)
    {
        std::vector<std::vector<double>> out((size_t)expectedRows);
        if (auto* a = v.getArray())
        {
            for (int r = 0; r < juce::jmin(expectedRows, a->size()); ++r)
                out[(size_t)r] = read1D((*a)[r]);
        }
        return out;
    }

    AiMixer::AiMixer() = default;

    bool AiMixer::loadV0(const juce::File& jsonFile)
    {
        loaded = false;
        loadError.clear();
        modelFileName = jsonFile.getFileName();
        if (!jsonFile.existsAsFile()) { loadError = "模型文件不存在"; return false; }
        auto root = juce::JSON::parse(jsonFile);
        auto* o = root.getDynamicObject();
        if (o == nullptr) { loadError = "JSON 解析失败"; return false; }
        if (o->getProperty("format").toString() != "shenglan-mix-v0") { loadError = "模型格式不匹配"; return false; }
        mean = read1D(o->getProperty("mean"));
        stdv = read1D(o->getProperty("std"));
        if (mean.size() != 19 || stdv.size() != 19) { loadError = "特征维度异常"; return false; }
        for (auto& s : stdv) if (s < 1e-6) s = 1.0;
        if (auto* ms = o->getProperty("models").getArray())
        {
            for (auto& mv : *ms)
            {
                auto* mo = mv.getDynamicObject();
                if (mo == nullptr) continue;
                Mlp m;
                m.dims = { 19, 32, 16, 1 };
                auto ws = read2D(mo->getProperty("W"), 1, 1);
                auto* warr = mo->getProperty("W").getArray();
                auto* barr = mo->getProperty("b").getArray();
                if (warr == nullptr || barr == nullptr || warr->size() != 3) continue;
                for (int l = 0; l < 3; ++l)
                {
                    auto mat = read2D((*warr)[l], m.dims[(size_t)l], m.dims[(size_t)l + 1]);
                    std::vector<double> flat;
                    flat.reserve(mat.size() * (size_t)m.dims[(size_t)l + 1]);
                    for (auto& row : mat) { row.resize((size_t)m.dims[(size_t)l + 1], 0.0); flat.insert(flat.end(), row.begin(), row.end()); }
                    m.W.push_back(std::move(flat));
                    auto bv = read1D((*barr)[l]);
                    bv.resize((size_t)m.dims[(size_t)l + 1], 0.0);
                    m.b.push_back(std::move(bv));
                }
                models.push_back(std::move(m));
            }
        }
        if (models.empty()) { loadError = "模型为空"; return false; }
        if (auto* co = o->getProperty("confidence").getDynamicObject())
        {
            confBase = (double)co->getProperty("base");
            confStdPenalty = (double)co->getProperty("stdPenalty");
            confMin = (double)co->getProperty("min");
            confMax = (double)co->getProperty("max");
        }
        loaded = true;
        return true;
    }

    juce::String AiMixer::modelInfoText() const
    {
        if (!loaded) return "V0 模型未加载 (" + (loadError.isNotEmpty() ? loadError : juce::String("未知原因")) + ")";
        return "V0 迷你混音模型 · " + juce::String((int)models.size()) + " 模型集成 · 19 维特征 · 32/16 隐藏层 · 权重文件 " + modelFileName;
    }

    std::vector<std::pair<juce::String, double>> AiMixer::predictV0(const std::vector<AiTrackState>& eligible, std::vector<double>& confidenceOut)
    {
        std::vector<std::pair<juce::String, double>> result;
        confidenceOut.assign((size_t)eligible.size(), 0.0);
        if (!loaded || eligible.empty()) return result;
        const int n = (int)eligible.size();
        std::vector<double> levels((size_t)n), peaks((size_t)n), lc((size_t)n);
        std::vector<std::array<double, 3>> bands((size_t)n);
        for (int i = 0; i < n; ++i)
        {
            levels[(size_t)i] = eligible[(size_t)i].levelDb;
            peaks[(size_t)i] = eligible[(size_t)i].peakDb;
            auto b3 = std::array<double, 3> { clampd(eligible[(size_t)i].bands[0], 0.0, 1.0), clampd(eligible[(size_t)i].bands[1], 0.0, 1.0), clampd(eligible[(size_t)i].bands[2], 0.0, 1.0) };
            const double s = b3[0] + b3[1] + b3[2];
            if (s <= 1e-9) b3 = { 1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0 }; else for (auto& x : b3) x /= s;
            bands[(size_t)i] = b3;
            double c = eligible[(size_t)i].centroidHz; if (c <= 0) c = 1000.0;
            lc[(size_t)i] = std::log2(juce::jmax(20.0, c)) / 10.0;
        }
        std::vector<double> sorted = levels; std::sort(sorted.begin(), sorted.end());
        const double medianL = sorted[sorted.size() / 2];
        const double maxP = *std::max_element(peaks.begin(), peaks.end());
        double mixLc = 0, mixBands[3] = { 0, 0, 0 };
        for (int i = 0; i < n; ++i) { mixLc += lc[(size_t)i]; for (int k = 0; k < 3; ++k) mixBands[k] += bands[(size_t)i][(size_t)k]; }
        mixLc /= n; for (auto& x : mixBands) x /= n;

        std::vector<double> predMean((size_t)n, 0.0), predStd((size_t)n, 0.0);
        for (int i = 0; i < n; ++i)
        {
            const auto& t = eligible[(size_t)i];
            const auto g = roleGroupName(t.role);
            std::vector<double> x = {
                levels[(size_t)i], peaks[(size_t)i], peaks[(size_t)i] - levels[(size_t)i],
                bands[(size_t)i][0], bands[(size_t)i][1], bands[(size_t)i][2], lc[(size_t)i],
                levels[(size_t)i] - medianL, peaks[(size_t)i] - maxP,
                bands[(size_t)i][0] - mixBands[0], bands[(size_t)i][1] - mixBands[1], bands[(size_t)i][2] - mixBands[2],
                lc[(size_t)i] - mixLc, n / 5.0,
                g == "drums" ? 1.0 : 0.0, g == "bass" ? 1.0 : 0.0, g == "harmony" ? 1.0 : 0.0,
                g == "lead" ? 1.0 : 0.0, g == "other" ? 1.0 : 0.0
            };
            for (int j = 0; j < 19; ++j) x[(size_t)j] = (x[(size_t)j] - mean[(size_t)j]) / stdv[(size_t)j];
            std::vector<double> preds;
            for (auto& m : models)
            {
                std::vector<double> h = x;
                for (int l = 0; l < 3; ++l)
                {
                    const int inD = m.dims[(size_t)l], outD = m.dims[(size_t)l + 1];
                    std::vector<double> out((size_t)outD, 0.0);
                    for (int j = 0; j < outD; ++j)
                    {
                        double s = m.b[(size_t)l][(size_t)j];
                        for (int k = 0; k < inD; ++k) s += h[(size_t)k] * m.W[(size_t)l][(size_t)k * outD + j];
                        out[(size_t)j] = (l < 2) ? juce::jmax(0.0, s) : s;
                    }
                    h = std::move(out);
                }
                preds.push_back(h.empty() ? 0.0 : h[0]);
            }
            double mu = 0; for (double p : preds) mu += p; mu /= preds.size();
            double var = 0; for (double p : preds) var += (p - mu) * (p - mu); var /= preds.size();
            predMean[(size_t)i] = mu; predStd[(size_t)i] = std::sqrt(var);
            double delta = std::round(clampd(mu, -1.5, 1.5) * 10.0) / 10.0;
            const double deadband = config.deadbandDb;
            if (std::abs(delta) < juce::jmax(0.2, deadband - 1e-9) || std::abs(delta) < 0.05)
                continue;
            const double conf = clampd(confBase - confStdPenalty * predStd[(size_t)i], confMin, confMax);
            confidenceOut[(size_t)i] = conf;
            result.push_back({ t.id, delta });
        }
        return result;
    }

    std::vector<AiAction> AiMixer::decideRules(const std::vector<AiTrackState>& tracks)
    {
        std::vector<AiAction> out;
        std::vector<const AiTrackState*> active;
        for (auto& t : tracks) if (!t.muted && !t.locked && t.active && t.levelDb > config.silenceFloorDb) active.push_back(&t);
        if (active.empty()) return out;
        auto eff = [](const AiTrackState& t) {
            double lvl = t.levelDb;
            if (roleGroupName(t.role) == "drums" && t.peakDb > -60.0) lvl = juce::jmax(lvl, t.peakDb - 4.0);
            return lvl;
        };
        std::vector<double> levels; for (auto* t : active) levels.push_back(eff(*t)); std::sort(levels.begin(), levels.end());
        const double median = levels[levels.size() / 2];
        for (auto* t : active)
        {
            const auto role = t->role.toLowerCase();
            double offset = -1.0;
            if (role == "drums" || role == "percussion") offset = 0.0;
            else if (role == "bass") offset = -0.5;
            else if (role == "chords" || role == "harmony") offset = -2.0;
            else if (role == "pad" || role == "atmos") offset = -3.0;
            else if (role == "lead" || role == "vocal" || role == "vocals" || role == "melody") offset = 0.5;
            else if (role == "sfx") offset = -2.0;
            const double excess = eff(*t) - (median + offset);
            if (std::abs(excess) <= juce::jmax(0.8, config.deadbandDb))
            {
                out.push_back({ t->id, "track", t->name, "规则引擎：电平与角色目标平衡，保持不变", "ignored", "rules", excess > 0 ? "lower" : "raise", 0.0, 0.0, t->aiTrimDb, 0.8, false });
                continue;
            }
            double delta = -clampd(excess * 0.45, -config.stepDb, config.stepDb);
            delta = std::round(delta * 10.0) / 10.0;
            if (std::abs(delta) < 0.1) continue;
            out.push_back({ t->id, "track", t->name,
                "规则引擎：" + roleLabel(t->role) + "相对中位电平 " + juce::String(excess, 1) + " dB，建议" + (delta > 0 ? "提升 " : "降低 ") + juce::String(std::abs(delta), 1) + " dB",
                "ok", "rules", delta > 0 ? "raise" : "lower", delta, delta, t->aiTrimDb + delta, 0.82, false });
        }
        return out;
    }

    AiDecision AiMixer::decide(const std::vector<AiTrackState>& tracksIn, const AiMasterState& master, const juce::String& modeOverride)
    {
        AiDecision dec;
        const auto mode = (modeOverride == "suggest" || modeOverride == "control") ? modeOverride : config.mode;
        const bool anySolo = std::any_of(tracksIn.begin(), tracksIn.end(), [](const AiTrackState& t) { return t.solo; });
        std::vector<AiTrackState> tracks;
        for (auto& tIn : tracksIn)
        {
            AiTrackState t = tIn;
            const bool audible = !t.muted && (t.solo || !anySolo) && !t.aiLocked;
            t.active = t.active && audible && t.levelDb > config.silenceFloorDb;
            tracks.push_back(t);
        }
        std::vector<AiTrackState> eligible;
        for (auto& t : tracks) if (t.active && !t.locked) eligible.push_back(t);
        dec.eligibleCount = (int)eligible.size();

        std::vector<AiAction> proposals;
        if (config.engine == "v0" && loaded)
        {
            dec.engineUsed = "v0";
            const auto t0 = std::chrono::steady_clock::now();
            std::vector<double> confs;
            auto preds2 = predictV0(eligible, confs);
            for (size_t k = 0; k < preds2.size(); ++k)
            {
                const auto& id = preds2[k].first;
                const double delta = preds2[k].second;
                const AiTrackState* tp = nullptr;
                int eligIdx = -1;
                for (int ei = 0; ei < (int)eligible.size(); ++ei) if (eligible[(size_t)ei].id == id) { tp = &eligible[(size_t)ei]; eligIdx = ei; break; }
                if (tp == nullptr) continue;
                const double conf = (eligIdx >= 0 && eligIdx < (int)confs.size()) ? confs[(size_t)eligIdx] : 0.7;
                double medianL = -90.0;
                { std::vector<double> lv; for (auto& e : eligible) lv.push_back(e.levelDb); std::sort(lv.begin(), lv.end()); medianL = lv.empty() ? -90.0 : lv[lv.size() / 2]; }
                const double rel = tp->levelDb - medianL;
                AiAction a;
                a.trackId = id; a.target = "track"; a.trackName = tp->name;
                a.requestedDb = delta; a.deltaDb = delta; a.newTrimDb = tp->aiTrimDb + delta;
                a.confidence = conf; a.source = "v0"; a.choice = delta > 0 ? "raise" : "lower";
                a.status = "ok";
                a.reason = "V0 小模型：该轨比混音中位电平" + juce::String(rel >= 0 ? "高 " : "低 ") + juce::String(std::abs(rel), 1) + " dB，"
                    + "综合音色/角色/频段预测需" + juce::String(delta > 0 ? "上调 " : "下调 ") + juce::String(std::abs(delta), 1) + " dB（5 模型集成置信 " + juce::String(conf, 2) + "）";
                proposals.push_back(a);
            }
            dec.modelMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        }
        else
        {
            dec.engineUsed = "rules";
            if (config.engine == "v0" && !loaded) { dec.fallback = true; dec.modelError = "V0 模型未加载，自动回退规则引擎"; }
            proposals = decideRules(tracks);
        }

        // 硬规则层
        const double now = nowSec();
        std::vector<AiAction> validated;
        bool safetyMaster = false;
        const bool clipRisk = master.peakDb > config.clipGuardPeakDb || master.clipping;
        auto validate = [&](const AiAction& prop, bool isMaster) -> AiAction {
            AiAction a = prop;
            const double requested = prop.requestedDb;
            a.requestedDb = std::round(requested * 100.0) / 100.0;
            const double curTrim = isMaster ? master.aiTrimDb : prop.newTrimDb - prop.deltaDb;
            const double step = isMaster ? config.masterStepDb : config.stepDb;
            const double maxTrim = isMaster ? config.maxMasterTrimDb : config.maxTrimDb;
            auto setIgnored = [&](const juce::String& why, const juce::String& st) {
                a.deltaDb = 0.0; a.newTrimDb = std::round(curTrim * 100.0) / 100.0; a.status = st; a.reason = why;
                return a;
            };
            if (std::abs(requested) < 0.01) { a.deltaDb = 0.0; a.status = "ignored"; a.reason = "保持不变"; return a; }
            if (a.confidence < config.confidenceMin && !a.safety)
                return setIgnored("置信度 " + juce::String(a.confidence, 2) + " 低于阈值 " + juce::String(config.confidenceMin, 2) + "，不执行（原建议 " + juce::String(requested, 1) + " dB）", "ignored");
            if (std::abs(requested) <= config.deadbandDb + 1e-9 && !a.safety)
                return setIgnored("变化量 " + juce::String(requested, 1) + " dB 在死区 ±" + juce::String(config.deadbandDb, 1) + " dB 内，保持不变", "ignored");
            double delta = clampd(requested, -step, step);
            juce::String clampedStage;
            if (std::abs(delta - requested) > 1e-6) clampedStage = "单步上限 ±" + juce::String(step, 1) + " dB";
            double targetVal = curTrim + delta;
            double newVal = clampd(targetVal, -maxTrim, maxTrim);
            double actual = newVal - curTrim;
            if (std::abs(newVal - targetVal) > 1e-6)
                clampedStage = (clampedStage.isNotEmpty() ? clampedStage + "；" : juce::String()) + "累计上限 ±" + juce::String(maxTrim, 1) + " dB";
            if (std::abs(actual) < 0.001)
                return setIgnored((clampedStage.isNotEmpty() ? clampedStage : juce::String("累计上限")) + "：已到累计偏移上限，无法继续调整", "clamped");
            a.status = clampedStage.isNotEmpty() ? "clamped" : "ok";
            a.deltaDb = std::round(actual * 100.0) / 100.0;
            a.newTrimDb = std::round(newVal * 100.0) / 100.0;
            if (clampedStage.isNotEmpty())
                a.reason = a.reason + "（已按硬规则截断：" + clampedStage + "，实际 " + juce::String(actual, 1) + " dB）";
            return a;
        };

        for (auto& p : proposals)
        {
            if (p.target == "master") continue;
            const AiTrackState* tp = nullptr;
            for (auto& t : tracks) if (t.id == p.trackId) { tp = &t; break; }
            if (tp == nullptr) continue;
            if (!tp->active)
            {
                AiAction a = p; a.deltaDb = 0.0; a.newTrimDb = tp->aiTrimDb; a.status = "skipped";
                juce::String why = tp->aiLocked ? "用户已锁定该轨 AI" : tp->muted ? "该轨已静音" : tp->locked ? "该轨已锁定" : (tp->levelDb <= config.silenceFloorDb ? "电平低于 -60 dB（无有效声音）" : "当前无有效声音");
                a.reason = "已跳过：" + why;
                validated.push_back(a);
                continue;
            }
            auto& h = history[p.trackId];
            if (now < h.freezeUntil)
            {
                AiAction a = p; a.deltaDb = 0.0; a.newTrimDb = tp->aiTrimDb; a.status = "frozen";
                a.reason = "防抖冻结中（剩余 " + juce::String(juce::jmax(0.0, h.freezeUntil - now), 1) + " 秒）：3 秒内来回摆不执行";
                validated.push_back(a);
                continue;
            }
            AiAction act = validate(p, false);
            if (mode == "control" && (act.status == "ok" || act.status == "clamped") && std::abs(act.deltaDb) > 0.01)
            {
                const double sign = act.deltaDb > 0 ? 1.0 : -1.0;
                if (h.lastSign != 0.0 && sign != h.lastSign && (now - h.lastTs) <= config.oscWindowSec)
                {
                    h.freezeUntil = now + config.freezeSec;
                    h.lastSign = 0.0;
                    act.status = "frozen"; act.deltaDb = 0.0; act.newTrimDb = tp->aiTrimDb;
                    act.reason = "检测到 3 秒内反向调整，按防抖规则冻结 " + juce::String((int)config.freezeSec) + " 秒，本次不执行";
                }
                else { h.lastSign = sign; h.lastTs = now; }
            }
            validated.push_back(act);
        }
        if (clipRisk)
        {
            AiAction m;
            m.trackId = "master"; m.target = "master"; m.trackName = "总线 Master";
            double need = -juce::jmin(config.masterStepDb, juce::jmax(0.6, std::abs(master.peakDb - (-1.0)) + 0.2));
            need = std::round(need * 10.0) / 10.0;
            m.requestedDb = need; m.confidence = 0.99; m.source = dec.engineUsed; m.choice = "safety"; m.safety = true;
            m.reason = "总线峰值 " + juce::String(master.peakDb, 1) + " dBFS 接近 0 dBFS，硬规则触发削波保护，优先降低总线 " + juce::String(std::abs(need), 1) + " dB";
            // 即使模型未给建议也强制生成
            validated.push_back(validate(m, true));
            safetyMaster = true;
        }
        juce::ignoreUnused(safetyMaster);
        // 排序：轨道顺序，master 最后
        std::vector<AiAction> sorted;
        for (auto& t : tracks)
            for (auto& a : validated) if (a.target == "track" && a.trackId == t.id) sorted.push_back(a);
        for (auto& a : validated) if (a.target == "master") sorted.push_back(a);
        dec.actions = std::move(sorted);
        dec.ok = true;
        return dec;
    }
}
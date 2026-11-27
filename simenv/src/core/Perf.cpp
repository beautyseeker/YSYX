// =============================================================================
// Perf.cpp —— Perf 类的实现：索引镜像、描述符表、报告/JSON 呈现、恒等式校验
// 设计依据见 docs/Perf_design.md §5.2~§5.4（镜像/防线）、§6.2（文本+JSON 契约）、§6.3（校验）。
// =============================================================================
#include "core/Perf.hpp"
#include "core/Config.hpp"   // PerfConfig（PERF_DETAIL / PERF_SNAP）
#include "core/IDut.hpp"
#include "common.h"          // Log / Assert / str()（ISA、PLATFORM 由 Makefile -D 注入）
#include <cstring>

namespace perfx {

const Desc kDescs[] = {
    // module  name              unit      idx
    {"IFU", "req_stall",        "cycles", IFU_BASE + IFU_REQ_STALL},
    {"IFU", "req_hs",           "cycles", IFU_BASE + IFU_REQ_HS},
    {"IFU", "resp_stall",       "cycles", IFU_BASE + IFU_RESP_STALL},
    {"IFU", "fetch",            "cycles", IFU_BASE + IFU_FETCH},
    {"IFU", "hold_stall",       "cycles", IFU_BASE + IFU_HOLD_STALL},
    {"IFU", "fire",             "count",  IFU_BASE + IFU_FIRE},
    {"LSU", "load_cnt",         "count",  LSU_BASE + LSU_LOAD_CNT},
    {"LSU", "load_cycle",       "cycles", LSU_BASE + LSU_LOAD_CYC},
    {"LSU", "ar_stall",         "cycles", LSU_BASE + LSU_AR_STALL},
    {"LSU", "r_stall",          "cycles", LSU_BASE + LSU_R_STALL},
    {"LSU", "store_cnt",        "count",  LSU_BASE + LSU_STORE_CNT},
    {"LSU", "store_cycle",      "cycles", LSU_BASE + LSU_STORE_CYC},
    {"LSU", "aw_w_cycle",       "cycles", LSU_BASE + LSU_AW_W_CYC},
    {"LSU", "b_stall",          "cycles", LSU_BASE + LSU_B_STALL},
    {"IC",  "inst_cnt",         "count",  IC_BASE + IC_INST_CNT},
    {"IC",  "hit_cnt",          "count",  IC_BASE + IC_HIT_CNT},
    {"IC",  "miss_cnt",         "count",  IC_BASE + IC_MISS_CNT},
    {"IC",  "bypass_cnt",       "count",  IC_BASE + IC_BYPASS_CNT},
    {"IC",  "idle_cyc",         "cycles", IC_BASE + IC_IDLE_CYC},
    {"IC",  "lookup_cyc",       "cycles", IC_BASE + IC_LOOKUP_CYC},
    {"IC",  "ar_cyc",           "cycles", IC_BASE + IC_AR_CYC},
    {"IC",  "r_cyc",            "cycles", IC_BASE + IC_R_CYC},
    {"IC",  "resp_cyc",         "cycles", IC_BASE + IC_RESP_CYC},
    {"IC",  "cbl_cyc",          "cycles", IC_BASE + IC_CBL_CYC},    // 可缓存访问总拍数（AMAT 分子）
    {"IC",  "hit_cyc",          "cycles", IC_BASE + IC_HIT_CYC},    // 其中命中部分
    {"IC",  "bypass_cyc",       "cycles", IC_BASE + IC_BYPASS_CYC}, // 直通访问总拍数
    {"IC",  "resp_cbl_cyc",     "cycles", IC_BASE + IC_RESP_CBL_CYC}, // RESP 中纯等消费端的拍数（AMAT 剔除）
    {"IC",  "resp_hit_cyc",     "cycles", IC_BASE + IC_RESP_HIT_CYC}, // 其中命中部分
    {"IC",  "tmt_cyc",          "cycles", IC_BASE + IC_MISS_STALL_CYC}, // TMT = miss x 缺失代价
    {"TOP", "cycle",            "cycles", TOP_BASE + TOP_CYCLE},
    {"TOP", "gap",              "cycles", TOP_BASE + TOP_GAP},
    {"TOP", "exu_done",         "count",  TOP_BASE + TOP_EXU_DONE},
    {"TOP", "branch_taken",     "count",  TOP_BASE + TOP_BRANCH_TAKEN},
    {"TOP", "ic_arb_wait",      "cycles", TOP_BASE + TOP_IC_ARB_WAIT},
    {"TOP", "lsu_rd_arb_wait",  "cycles", TOP_BASE + TOP_LSU_RD_ARB_WAIT},
    {"TOP", "lsu_wr_arb_wait",  "cycles", TOP_BASE + TOP_LSU_WR_ARB_WAIT},
};
const size_t kNrDescs = sizeof(kDescs) / sizeof(kDescs[0]);

// 名字表：顺序必须等于 perf_pkg.sv 的 inst_class_e / perf_region_e，报告里直接打印
const char *const kInstClassNames[kInstClass] = {
    "ALU_R", "ALU_I", "UPPER", "LOAD", "STORE", "BRANCH",
    "JAL", "JALR", "CSR", "SYSTEM", "OTHER",
};

const char *const kRegionNames[kRegion] =
#if defined(PLATFORM_SOC)
    {"RG_SRAM", "RG_MROM", "RG_FLASH", "RG_PSRAM", "RG_SDRAM", "RG_CLINT", "RG_MMIO", "RG_OTHER"};
#else
    {"RG_PMEM", "RG_UART", "RG_CLINT", "RG_OTHER"};
#endif

// 直方图桶名：桶 b 的含义 = 延迟 b+1 拍，末桶 = ">= 8"（语义在 perf_pkg.sv 的 HIST 段）
const char *const kHistBucketNames[kHistBucket] =
    {"1", "2", "3", "4", "5", "6", "7", ">=8"};
// JSON 键名：只用 [A-Za-z0-9_]（'=' '>' 不进键名），与 kHistBucketNames 同序同义
const char *const kHistBucketKeys[kHistBucket] =
    {"b1", "b2", "b3", "b4", "b5", "b6", "b7", "ge8"};

}  // namespace perfx


namespace {

// 旧 RTL perf_div() 的语义：分母为 0 返回 0.0（不是 inf/nan）—— 逐字节对拍要求一致
double ratio(unsigned long long a, unsigned long long b) {
    return (b == 0) ? 0.0 : static_cast<double>(a) / static_cast<double>(b);
}

// 手写 JSON 的逗号纪律：每个成员之前调用一次（第一次不加逗号，见 §10 的"不引入 JSON 库"）
const char *sep(bool &first) {
    const char *s = first ? "" : ",\n";
    first = false;
    return s;
}

// perf_flat 每个字的可读名（只服务 DETAIL=2 的"逐计数器"与 ABI 核查，不进任何契约）
void raw_name(int idx, char *out, size_t n) {
    const int k = idx - perfx::IFU_BASE, l = idx - perfx::LSU_BASE;
    const int c = idx - perfx::TOP_BASE, h = idx - perfx::HIST_BASE;
    const int ic = idx - perfx::IC_BASE;
    if (idx == perfx::HDR_ABI) { snprintf(out, n, "hdr.abi"); return; }
    if (idx == perfx::HDR_NR)  { snprintf(out, n, "hdr.nr");  return; }
    for (size_t i = 0; i < perfx::kNrDescs; i++) {
        if (perfx::kDescs[i].idx == idx) {
            snprintf(out, n, "%s.%s", perfx::kDescs[i].module, perfx::kDescs[i].name);
            return;
        }
    }
    if (k >= perfx::IFU_RGN_CNT && k < perfx::IFU_RGN_CYC + perfx::kRegion) {
        const bool cyc = (k >= perfx::IFU_RGN_CYC);
        snprintf(out, n, "IFU.region[%s].fetch_%s",
                 perfx::kRegionNames[k - (cyc ? perfx::IFU_RGN_CYC : perfx::IFU_RGN_CNT)], cyc ? "cyc" : "cnt");
        return;
    }
    if (l >= perfx::LSU_LD_RGN_CNT && l < perfx::LSU_ST_RGN_CYC + perfx::kRegion) {
        const int  seg = (l - perfx::LSU_LD_RGN_CNT) / perfx::kRegion;   // 0..3
        static const char *const what[4] = {"load_cnt", "load_cyc", "store_cnt", "store_cyc"};
        const int  seg_base[4] = {perfx::LSU_LD_RGN_CNT, perfx::LSU_LD_RGN_CYC,
                                  perfx::LSU_ST_RGN_CNT, perfx::LSU_ST_RGN_CYC};
        snprintf(out, n, "LSU.region[%s].%s", perfx::kRegionNames[l - seg_base[seg]], what[seg]);
        return;
    }
    if (c >= perfx::TOP_CLASS_CNT && c < perfx::TOP_CLASS_CYC + perfx::kInstClass) {
        const bool cyc = (c >= perfx::TOP_CLASS_CYC);
        snprintf(out, n, "TOP.class_%s[%s]", cyc ? "cyc" : "cnt",
                 perfx::kInstClassNames[c - (cyc ? perfx::TOP_CLASS_CYC : perfx::TOP_CLASS_CNT)]);
        return;
    }
    if (idx == perfx::TOP_LIVE_IFU_VALID)    { snprintf(out, n, "TOP.live_ifu_valid");    return; }
    if (idx == perfx::TOP_LIVE_IFU_INFLIGHT) { snprintf(out, n, "TOP.live_ifu_inflight"); return; }
    if (ic >= perfx::IC_HIST_AXI && ic < perfx::IC_HIST_AXI + perfx::kHistBucket) {
        snprintf(out, n, "IC.hist_axi[%s]", perfx::kHistBucketNames[ic - perfx::IC_HIST_AXI]);
        return;
    }
    if (h >= 0 && h < perfx::HIST_NR_CNT) {
        const bool lsu = (h >= perfx::kHistBucket);
        snprintf(out, n, "%s.hist_%s[%s]", lsu ? "LSU" : "IFU", lsu ? "load" : "fetch",
                 perfx::kHistBucketNames[h - (lsu ? perfx::kHistBucket : 0)]);
        return;
    }
    snprintf(out, n, "raw[%d]", idx);
}

}  // namespace

void Perf::bind(IDut &dut) {
    dut_   = &dut;
    count_ = dut.perf_count();
    if (count_ == 0) {
        Log("perf: RTL 没编 perf 计数（PERF=0），性能报告关闭");   // 防线 2：安静降级
    }
}

void Perf::configure(const PerfConfig &cfg) {
    detail_        = cfg.detail;
    snap_interval_ = cfg.snap;   // P2：0 = 不采 ROI（JSON 里就没有 "series"）
}

void Perf::reset() {
    raw_.assign(perfx::kExpectedCount, 0);
    roi_.clear();
    commit_nr_ = commit_cycle_sum_ = 0;
    first_commit_cycle_ = last_commit_cycle_ = 0;
    flow_break_nr_ = 0;
    engine_cycles_ = 0;
}

void Perf::capture() {
    if (count_ == 0) {
        return;
    }
    raw_.assign(count_, 0);
    dut_->read_perf(raw_.data());
    // 防线 3：RTL 与 C++ 的镜像漂移当场死，而不是印出莫名其妙的数
    Assert(raw_[perfx::HDR_ABI] == perfx::kAbiVersion && raw_[perfx::HDR_NR] == perfx::kExpectedCount,
           "perf ABI mismatch: RTL(abi=%llu, n=%llu) vs C++(abi=%u, n=%llu); 同步 perf_pkg.sv 与 core/Perf.hpp",
           (unsigned long long)raw_[perfx::HDR_ABI], (unsigned long long)raw_[perfx::HDR_NR],
           perfx::kAbiVersion, (unsigned long long)perfx::kExpectedCount);
    run_checks();   // 采一次 → 文本/JSON/退出码共用同一份判定（§5.2）
}

// 提交级派生：cycle_nr 与 RTL 都从 CPU 实际复位释放开始计数。
void Perf::on_commit(uint64_t cycle_nr, uint32_t inst, uint32_t pc, uint32_t pc_next) {
    if (commit_nr_ == 0) {
        first_commit_cycle_ = cycle_nr;
    }
    ++commit_nr_;
    commit_cycle_sum_ += cycle_nr;
    last_commit_cycle_ = cycle_nr;
    if (pc_next != pc + 4) {
        ++flow_break_nr_;   // 非顺序流：条件分支 taken / JAL / JALR 都算
    }
    (void)inst;             // 分类仍由 RTL 的 inst_class 表决（不在 C++ 重写译码）
}

// P2.1：ROI 快照。窗口口径 = 相对上一个快照的增量（JSON 的 "series" 里逐窗给；见 §6.2 的 series）。
void Perf::on_cycle(uint64_t cycle_nr) {
    engine_cycles_ = cycle_nr;
    if (count_ == 0 || cycle_nr == 0 || snap_interval_ == 0 || cycle_nr % snap_interval_ != 0) {
        return;
    }
    Roi s;
    s.cycle  = cycle_nr;
    s.window = snap_interval_;
    s.raw.assign(count_, 0);
    dut_->read_perf(s.raw.data());
    roi_.push_back(std::move(s));
}

// 某模块的标量计数器段：行序/名字/单位全部来自描述符表（加指标时这里零改动，§5.3）。
// IFU 的 cycles 行额外给"占非 fire 周期"的百分比 —— 六态之和 == 总周期，这个分母才有意义。
void Perf::print_module(FILE *fp, const char *module, const View &v) const {
    const bool ifu = (strcmp(module, "IFU") == 0);
    if (ifu) {
        fprintf(fp, "---- IFU ----  (%llu non-fire cycles; %% of them for cycles rows)\n",
                v[perfx::TOP_BASE + perfx::TOP_CYCLE] - v[perfx::IFU_BASE + perfx::IFU_FIRE]);
    } else {
        fprintf(fp, "---- %s ----\n", module);
    }
    for (size_t i = 0; i < perfx::kNrDescs; i++) {
        const perfx::Desc &d = perfx::kDescs[i];
        if (strcmp(d.module, module) != 0) {
            continue;
        }
        const bool is_cyc = (strcmp(d.unit, "cycles") == 0);
        if (ifu && is_cyc) {
            const u64 no_fire = v[perfx::TOP_BASE + perfx::TOP_CYCLE] - v[perfx::IFU_BASE + perfx::IFU_FIRE];
            fprintf(fp, "  %-22s %10llu %7.2f%%\n", d.name, v[d.idx], 100.0 * ratio(v[d.idx], no_fire));
        } else {
            fprintf(fp, "  %-22s %10llu %s\n", d.name, v[d.idx], is_cyc ? "cycles" : "count");
        }
    }
}

// 区域数组：detail>=2 打全部行（含 0），否则只打非 0（沿用 P0 的省略规则，§6.1 清单 5）
void Perf::print_regions(FILE *fp, const char *module, const View &v) const {
    if (strcmp(module, "IFU") == 0) {
        for (int i = 0; i < perfx::kRegion; i++) {
            const u64 n = v[perfx::IFU_BASE + perfx::IFU_RGN_CNT + i];
            const u64 c = v[perfx::IFU_BASE + perfx::IFU_RGN_CYC + i];
            if ((n | c) == 0 && detail_ < 2) {
                continue;
            }
            fprintf(fp, "  %-9s fetches %8llu  cycles %8llu  avg latency %7.2f\n",
                    perfx::kRegionNames[i], n, c, ratio(c, n));
        }
        return;
    }
    for (int i = 0; i < perfx::kRegion; i++) {
        const u64 ln = v[perfx::LSU_BASE + perfx::LSU_LD_RGN_CNT + i];
        const u64 lc = v[perfx::LSU_BASE + perfx::LSU_LD_RGN_CYC + i];
        const u64 sn = v[perfx::LSU_BASE + perfx::LSU_ST_RGN_CNT + i];
        const u64 sc = v[perfx::LSU_BASE + perfx::LSU_ST_RGN_CYC + i];
        if ((ln | lc | sn | sc) == 0 && detail_ < 2) {
            continue;
        }
        fprintf(fp, "  %-9s loads %8llu (avg %7.2f)  stores %8llu (avg %7.2f)\n",
                perfx::kRegionNames[i], ln, ratio(lc, ln), sn, ratio(sc, sn));
    }
}

// 延迟直方图：桶 b = 延迟 b+1 拍，末桶 = ">=8"。avg 把末桶按 8 算，故只在末桶非空时才是下界估计。
void Perf::print_hist(FILE *fp, const char *label, int base, const View &v) const {
    u64 n = 0, sum = 0;
    for (int i = 0; i < perfx::kHistBucket; i++) {
        n   += v[base + i];
        sum += v[base + i] * (u64)(i + 1);
    }
    fprintf(fp, "  %-11s n %8llu  avg %6.2f (last bucket counted as 8)\n", label, n, ratio(sum, n));
    for (int i = 0; i < perfx::kHistBucket; i++) {
        if (v[base + i] == 0 && detail_ < 2) {
            continue;
        }
        fprintf(fp, "    %-4s cycles %8llu %7.2f%%\n", perfx::kHistBucketNames[i], v[base + i],
                100.0 * ratio(v[base + i], n));
    }
}

// 提交级派生，保留独立采集值供 RTL/引擎交叉核对。
void Perf::print_engine(FILE *fp) const {
    const u64 rtl_insts = raw_[perfx::IFU_BASE + perfx::IFU_FIRE];
    const long long diff = (long long)commit_nr_ - (long long)rtl_insts;
    fprintf(fp, "---- engine (commit level) ----\n");
    fprintf(fp, "  commits %llu  (RTL fire %llu, diff %+lld)\n", commit_nr_, rtl_insts, diff);
    if (commit_nr_ != 0) {
        fprintf(fp, "  engine cycle first %llu  last %llu  avg gap %.2f\n",
                first_commit_cycle_, last_commit_cycle_,
                ratio(last_commit_cycle_ - first_commit_cycle_, commit_nr_ - 1));
        fprintf(fp, "  non-sequential commits (pc_next != pc+4) %llu  (%.2f%%)\n",
                flow_break_nr_, 100.0 * ratio(flow_break_nr_, commit_nr_));
    }
}


void Perf::report(FILE *fp) const {
    if (count_ == 0) {
        return;   // 该构建没编 perf：安静降级（bind() 已 Log 过一次）
    }
    const View all{raw_, nullptr};
    const u64 cycles = all[perfx::TOP_BASE + perfx::TOP_CYCLE];
    const u64 insts  = all[perfx::IFU_BASE + perfx::IFU_FIRE];

    size_t pass = 0;
    for (const Check &c : checks_) {
        pass += c.ok;
    }

    fprintf(fp, "\n");
    fprintf(fp, "==================== NPC performance counters ====================\n");
    fprintf(fp, "cycles %llu  insts %llu  IPC %.4f  CPI %.2f\n", cycles, insts,
            ratio(insts, cycles), ratio(cycles, insts));
    if (detail_ == 0) {   // §5.6：0 = 只打总览
        fprintf(fp, "checks %zu/%zu PASS\n", pass, checks_.size());
        fprintf(fp, "===================================================================\n");
        return;
    }

    // ---- IFU：标量行（描述符驱动）+ 区域 + 直方图 ----
    // 六态全在 IFU 内部可观测（Icache 的 req_ready/resp_valid），不再需要从顶层剥离"等仲裁器"。
    print_module(fp, "IFU", all);
    print_regions(fp, "IFU", all);
    // 标 "REQ->RESP" 是必须的：区域表的 fetch 延迟从六态算起（含 IDLE 阶段），与这里口径不同
    print_hist(fp, "IFU REQ->RESP", perfx::HIST_IFU_FETCH, all);

    // ---- LSU：标量行 + 每访问的延迟分解 + 区域 + 直方图 ----
    print_module(fp, "LSU", all);
    const u64 loads  = all[perfx::LSU_BASE + perfx::LSU_LOAD_CNT];
    const u64 stores = all[perfx::LSU_BASE + perfx::LSU_STORE_CNT];
    const u64 rd_arb = all[perfx::TOP_BASE + perfx::TOP_LSU_RD_ARB_WAIT];
    fprintf(fp, "    per load: arbiter %.2f + AR wait %.2f + AR hs 1 + R wait %.2f + R return 1\n",
            ratio(rd_arb, loads),
            ratio(all[perfx::LSU_BASE + perfx::LSU_AR_STALL] - rd_arb, loads),
            ratio(all[perfx::LSU_BASE + perfx::LSU_R_STALL], loads));
    fprintf(fp, "    per store: AW/W phase %.2f (arbiter %.2f) + B wait %.2f + B return 1\n",
            ratio(all[perfx::LSU_BASE + perfx::LSU_AW_W_CYC], stores),
            ratio(all[perfx::TOP_BASE + perfx::TOP_LSU_WR_ARB_WAIT], stores),
            ratio(all[perfx::LSU_BASE + perfx::LSU_B_STALL], stores));
    print_regions(fp, "LSU", all);
    print_hist(fp, "LSU AR->R", perfx::HIST_LSU_LOAD, all);   // 口径同 IFU：AR 握手 → R 返回的拍数

    // ---- IC（v3）：命中/缺失/直通 + AMAT + 五态分解 + AXI 事务延迟（miss 与 bypass 共用一条后端路径）----
    print_module(fp, "IC", all);
    const u64 ic_inst = all[perfx::IC_BASE + perfx::IC_INST_CNT];
    const u64 ic_hit  = all[perfx::IC_BASE + perfx::IC_HIT_CNT];
    const u64 ic_miss = all[perfx::IC_BASE + perfx::IC_MISS_CNT];
    const u64 ic_byp  = all[perfx::IC_BASE + perfx::IC_BYPASS_CNT];
    const u64 ic_cbl  = all[perfx::IC_BASE + perfx::IC_CBL_CYC];
    const u64 ic_hitc = all[perfx::IC_BASE + perfx::IC_HIT_CYC];
    const u64 ic_rc   = all[perfx::IC_BASE + perfx::IC_RESP_CBL_CYC];   // RESP 中纯等消费端的拍数
    const u64 ic_rh   = all[perfx::IC_BASE + perfx::IC_RESP_HIT_CYC];
    const u64 ic_tmt  = all[perfx::IC_BASE + perfx::IC_MISS_STALL_CYC];  // 缺失总时间
    const u64 ic_cbln = ic_hit + ic_miss;          // 可缓存访问数（== lookup 拍数，校验 17）
    const double miss_pen = ratio(ic_tmt, ic_miss);
    // 两个比例的分母不同（可缓存访问 / 全部取指），分行写清免得相加
    fprintf(fp, "    cacheable %llu/%llu fetches (%.2f%%): hit %.2f%%, miss %.2f%%\n", ic_cbln, ic_inst,
            100.0 * ratio(ic_cbln, ic_inst), 100.0 * ratio(ic_hit, ic_cbln),
            100.0 * ratio(ic_miss, ic_cbln));
    fprintf(fp, "    bypass %llu (%.2f%% of fetches)\n", ic_byp, 100.0 * ratio(ic_byp, ic_inst));
    // TMT = 缺失次数 x 缺失代价（§6.3）：DSE 里替代 IPC 的趋势指标，越小 IPC 越大
    fprintf(fp, "    TMT %llu cycles = miss %llu x %.2f miss-pen (%.2f%% of cycles, %.0f per 1k inst)\n",
            ic_tmt, ic_miss, miss_pen, 100.0 * ratio(ic_tmt, cycles), ratio(1000 * ic_tmt, insts));
    // AMAT 用**延迟**口径：分子 = 五态拍数 - RESP 里等消费端的拍数 + 每访问 1 拍交付。
    // RESP 正常只剩交付那一拍时退化为 cbl_cyc；被下游反压拉长也不污染 AMAT（§6.3 "AMAT 口径"）。
    const u64 cbl_lat      = ic_cbl - ic_rc + ic_cbln;
    const u64 hit_lat_cyc  = ic_hitc - ic_rh + ic_hit;
    const u64 miss_lat_cyc = (ic_cbl - ic_hitc) - (ic_rc - ic_rh) + ic_miss;
    const double hit_lat = ratio(hit_lat_cyc, ic_hit);
    const double amat    = ratio(cbl_lat, ic_cbln);
    if (ic_cbln == 0) {
        fprintf(fp, "    AMAT n/a (no cacheable access: all bypass)\n");
    } else if (ic_miss == 0) {
        fprintf(fp, "    AMAT %.2f = hit-lat %.2f (no miss)\n", amat, hit_lat);
    } else if (ic_hit == 0) {   // 无命中 → hit-lat 无定义，只给总量（pen 仍是 TMT/miss）
        fprintf(fp, "    AMAT %.2f = miss-lat %.2f (no hit)\n", amat, ratio(miss_lat_cyc, ic_miss));
    } else {
        // miss-pen 取 TMT/miss（与上一行同源）→ AMAT == hit-lat + miss-rate x miss-pen 严格恒等
        fprintf(fp, "    AMAT %.2f = hit-lat %.2f + miss %.2f%% x %.2f miss-pen\n",
                amat, hit_lat, 100.0 * ratio(ic_miss, ic_cbln), miss_pen);
    }
    fprintf(fp, "    (latency basis: %llu resp cycles waiting on consumer excluded)\n",
            ic_rc - ic_cbln);

    print_hist(fp, "IC AR->R", perfx::IC_BASE + perfx::IC_HIST_AXI, all);   // 每条 AXI 事务（miss + bypass）的拍数

    // ---- TOP：标量行 + 指令混合表 ----
    print_module(fp, "TOP", all);
    fprintf(fp, "---- instruction mix (cycles = fire-to-fire interval) ----\n");
    fprintf(fp, "  %10s %10s %8s %12s %10s\n", "class", "count", "ratio", "cycles", "avg_cyc");
    for (int i = 0; i < perfx::kInstClass; i++) {
        const u64 c_cnt = all[perfx::TOP_BASE + perfx::TOP_CLASS_CNT + i];
        const u64 c_cyc = all[perfx::TOP_BASE + perfx::TOP_CLASS_CYC + i];
        fprintf(fp, "  %10s %10llu %7.2f%% %12llu %10.2f\n", perfx::kInstClassNames[i], c_cnt,
                100.0 * ratio(c_cnt, insts), c_cyc, ratio(c_cyc, c_cnt));
    }
    const u64 branch_cnt = all[perfx::TOP_BASE + perfx::TOP_CLASS_CNT + perfx::ICLASS_BRANCH];
    fprintf(fp, "  branch taken %llu / %llu (%.2f%%)\n",
            all[perfx::TOP_BASE + perfx::TOP_BRANCH_TAKEN], branch_cnt,
            100.0 * ratio(all[perfx::TOP_BASE + perfx::TOP_BRANCH_TAKEN], branch_cnt));
    fprintf(fp, "  EXU done %llu\n", all[perfx::TOP_BASE + perfx::TOP_EXU_DONE]);

    // ---- 引擎口径（P1.3）与 ROI 序列（P2.1）----
    print_engine(fp);
    if (!roi_.empty()) {
        fprintf(fp, "---- ROIs (window = %llu cycles, deltas) ----\n", (unsigned long long)roi_[0].window);
        for (size_t i = 0; i < roi_.size(); i++) {
            const View v{roi_[i].raw, i == 0 ? nullptr : &roi_[i - 1].raw};
            const u64 wc = v[perfx::TOP_BASE + perfx::TOP_CYCLE];
            const u64 wi = v[perfx::IFU_BASE + perfx::IFU_FIRE];
            fprintf(fp, "  %6zu @cycle %-10llu cycles %-10llu insts %-10llu IPC %.4f  CPI %.2f\n", i,
                    (unsigned long long)roi_[i].cycle, wc, wi, ratio(wi, wc), ratio(wc, wi));
        }
    }

    // ---- 校验：算在 run_checks()，这里只按契约行序打印（§6.3）----
    fprintf(fp, "---- consistency checks ----\n");
    for (const Check &c : checks_) {
        fprintf(fp, "  [%s] %s : %llu == %llu\n", c.ok ? "PASS" : "FAIL", c.name, c.lhs, c.rhs);
    }

    if (detail_ >= 2) {   // 逐计数器：原始字 + 描述符名（ABI 漂移核查用）
        char name[64];
        fprintf(fp, "---- raw counters (flat ABI, abi=%u, n=%zu) ----\n", perfx::kAbiVersion, count_);
        for (size_t i = 0; i < count_; i++) {
            raw_name((int)i, name, sizeof(name));
            fprintf(fp, "  [%3zu] %-32s %llu\n", i, name, (unsigned long long)all[(int)i]);
        }
    }
    fprintf(fp, "===================================================================\n");
}

// 恒等式校验：名字与顺序是文本/退出码契约，**新增只能追加在末尾**（§6.3；v2 追加 13/14 两条直方图）。
// 只算不打印 —— 文本报告、JSON、PERF_CHECK_EXIT 三者共用这一份判定（§5.2）。
void Perf::run_checks() {
    const auto insts        = ifu(perfx::IFU_FIRE);
    const auto cycles       = top(perfx::TOP_CYCLE);
    const auto fetch_cycles = ifu(perfx::IFU_REQ_STALL) + ifu(perfx::IFU_REQ_HS) +
                              ifu(perfx::IFU_RESP_STALL) + ifu(perfx::IFU_FETCH);

    u64 sum_cnt = 0, sum_cycle = 0;
    for (int i = 0; i < perfx::kInstClass; i++) {
        sum_cnt   += top(perfx::TOP_CLASS_CNT + i);
        sum_cycle += top(perfx::TOP_CLASS_CYC + i);
    }
    const auto cls     = [this](int k) { return top(perfx::TOP_CLASS_CNT + k); };
    const auto alu_cnt = cls(perfx::ICLASS_ALU_R) + cls(perfx::ICLASS_ALU_I) + cls(perfx::ICLASS_UPPER) +
                         cls(perfx::ICLASS_LOAD)  + cls(perfx::ICLASS_STORE) + cls(perfx::ICLASS_BRANCH) +
                         cls(perfx::ICLASS_JALR);
    u64 rgn_sum = 0, hist_ifu = 0, hist_lsu = 0, hist_axi = 0;
    for (int i = 0; i < perfx::kRegion; i++) {
        rgn_sum += ifu(perfx::IFU_RGN_CYC + i);
    }
    for (int i = 0; i < perfx::kHistBucket; i++) {   // P2.2：直方图必须一个访问都不丢
        hist_ifu += at(perfx::HIST_IFU_FETCH + i);
        hist_lsu += at(perfx::HIST_LSU_LOAD + i);
        hist_axi += at(perfx::IC_BASE + perfx::IC_HIST_AXI + i);
    }

    checks_.clear();
    checks_ok_ = true;
    const auto ck = [this](const char *name, u64 lhs, u64 rhs) {
        const bool ok = (lhs == rhs);
        checks_.push_back(Check{name, ok, lhs, rhs});
        checks_ok_ &= ok;
    };
    ck("sum(class) == IFU fire", sum_cnt, insts);
    ck("IFU fetch == fire + inst in HOLD", ifu(perfx::IFU_FETCH), insts + top(perfx::TOP_LIVE_IFU_VALID));
    ck("IFU req hs == fetch + fetch in flight", ifu(perfx::IFU_REQ_HS),
       ifu(perfx::IFU_FETCH) + top(perfx::TOP_LIVE_IFU_INFLIGHT));
    ck("IFU 6-way breakdown == cycles", fetch_cycles + ifu(perfx::IFU_HOLD_STALL) + insts, cycles);
    ck("IFU region cycles == fetch cycles", rgn_sum, fetch_cycles);
    ck("class LOAD == LSU loads", cls(perfx::ICLASS_LOAD), lsu(perfx::LSU_LOAD_CNT));
    ck("class STORE == LSU stores", cls(perfx::ICLASS_STORE), lsu(perfx::LSU_STORE_CNT));
    ck("EXU done == ALU-using classes", top(perfx::TOP_EXU_DONE), alu_cnt);
    ck("load cycles == AR wait + R wait + 2*loads", lsu(perfx::LSU_LOAD_CYC),
       lsu(perfx::LSU_AR_STALL) + lsu(perfx::LSU_R_STALL) + 2 * lsu(perfx::LSU_LOAD_CNT));
    ck("store cycles == AW/W + B wait + stores", lsu(perfx::LSU_STORE_CYC),
       lsu(perfx::LSU_AW_W_CYC) + lsu(perfx::LSU_B_STALL) + lsu(perfx::LSU_STORE_CNT));
    ck("IFU HOLD stall == LSU busy cycles", ifu(perfx::IFU_HOLD_STALL),
       (lsu(perfx::LSU_LOAD_CYC) - lsu(perfx::LSU_LOAD_CNT)) +
       (lsu(perfx::LSU_STORE_CYC) - lsu(perfx::LSU_STORE_CNT)));
    // tail 使用 RTL 自己的 gap，与按类累计的周期分解相加。
    ck("sum(class cycles) + tail == cycles", sum_cycle + top(perfx::TOP_GAP), cycles);
    ck("IFU fetch histogram == IFU fetch", hist_ifu, ifu(perfx::IFU_FETCH));      // v2 追加
    ck("LSU load histogram == LSU loads", hist_lsu, lsu(perfx::LSU_LOAD_CNT));    // v2 追加
    // ---- v3 追加：IC 块（15~19）----
    const auto ic_inst = ic(perfx::IC_INST_CNT);
    const auto ic_axi  = ic(perfx::IC_MISS_CNT) + ic(perfx::IC_BYPASS_CNT);   // 走 AXI 的请求数
    ck("IC 5-way breakdown == cycles", ic(perfx::IC_IDLE_CYC) + ic(perfx::IC_LOOKUP_CYC) +
       ic(perfx::IC_AR_CYC) + ic(perfx::IC_R_CYC) + ic(perfx::IC_RESP_CYC), cycles);
    ck("IC inst == hit + miss + bypass", ic_inst,
       ic(perfx::IC_HIT_CNT) + ic(perfx::IC_MISS_CNT) + ic(perfx::IC_BYPASS_CNT));
    ck("IC lookup == hit + miss", ic(perfx::IC_LOOKUP_CYC),
       ic(perfx::IC_HIT_CNT) + ic(perfx::IC_MISS_CNT));
    ck("IC hist == AXI transactions", hist_axi, ic_axi);
    ck("IFU req hs == IC inst", ifu(perfx::IFU_REQ_HS), ic_inst);   // IFU↔IC 是同一个握手
    // 同一批拍按"访问类别"再分一次，必须与按"状态"分的结果相等（AMAT 分子即 cbl_cyc）
    ck("IC cacheable + bypass cycles == busy cycles",
       ic(perfx::IC_CBL_CYC) + ic(perfx::IC_BYPASS_CYC),
       ic(perfx::IC_INST_CNT) + ic(perfx::IC_LOOKUP_CYC) + ic(perfx::IC_AR_CYC) +
       ic(perfx::IC_R_CYC) + ic(perfx::IC_RESP_CYC));
    // 21（v3.1 TMT）：miss 段的拍数再按"AXI 等待"单列一遍，与按类别分的结果必须对得上
    ck("IC miss cycles == miss x 2 + TMT + miss resp wait",
       ic(perfx::IC_CBL_CYC) - ic(perfx::IC_HIT_CYC),
       2 * ic(perfx::IC_MISS_CNT) + ic(perfx::IC_MISS_STALL_CYC) +
       (ic(perfx::IC_RESP_CBL_CYC) - ic(perfx::IC_RESP_HIT_CYC)));
}

// -----------------------------------------------------------------------------
// JSON（P1.2 快照 + P2.1 ROI 序列）：schema 的稳定性≈判据的稳定性，发布即对外契约（§6.2）。
// 手写不引库：键名/桶名只由 [A-Za-z0-9_] 与 '<' '>' 组成，program 取镜像文件名，都无需转义（§10 反模式 4）。
// -----------------------------------------------------------------------------
void Perf::dump_json(FILE *fp, const char *program) const {
    if (count_ == 0) {
        return;   // 该构建没编 perf：安静降级（同 report()）
    }
    const View all{raw_, nullptr};
    const u64 cycles       = all[perfx::TOP_BASE + perfx::TOP_CYCLE];
    const u64 insts        = all[perfx::IFU_BASE + perfx::IFU_FIRE];
    const u64 fetch_cycles = all[perfx::IFU_BASE + perfx::IFU_REQ_STALL] +
                             all[perfx::IFU_BASE + perfx::IFU_REQ_HS] +
                             all[perfx::IFU_BASE + perfx::IFU_RESP_STALL] +
                             all[perfx::IFU_BASE + perfx::IFU_FETCH];
    const u64 ic_arb  = all[perfx::TOP_BASE + perfx::TOP_IC_ARB_WAIT];
    const u64 ic_inst = all[perfx::IC_BASE + perfx::IC_INST_CNT];
    const u64 ic_axi  = all[perfx::IC_BASE + perfx::IC_MISS_CNT] +
                        all[perfx::IC_BASE + perfx::IC_BYPASS_CNT];   // 走 AXI 的事务数
    const u64 ic_hit  = all[perfx::IC_BASE + perfx::IC_HIT_CNT];
    const u64 ic_miss = all[perfx::IC_BASE + perfx::IC_MISS_CNT];
    const u64 ic_cbl  = all[perfx::IC_BASE + perfx::IC_CBL_CYC];
    const u64 ic_hitc = all[perfx::IC_BASE + perfx::IC_HIT_CYC];
    const u64 ic_rc   = all[perfx::IC_BASE + perfx::IC_RESP_CBL_CYC];
    const u64 ic_rh   = all[perfx::IC_BASE + perfx::IC_RESP_HIT_CYC];
    const u64 ic_tmt  = all[perfx::IC_BASE + perfx::IC_MISS_STALL_CYC];
    // AMAT 延迟口径（与文本同式）：剔掉 RESP 等消费端的拍数，每访问只留 1 拍交付
    const u64 cbl_lat     = ic_cbl - ic_rc + ic_hit + ic_miss;
    const u64 hit_lat_cyc = ic_hitc - ic_rh + ic_hit;

    fprintf(fp, "{\n");
    fprintf(fp, "  \"abi\": %u,\n", perfx::kAbiVersion);
    fprintf(fp, "  \"isa\": \"%s\",\n", str(ISA));
    fprintf(fp, "  \"platform\": \"%s\",\n", str(PLATFORM));
    fprintf(fp, "  \"program\": \"%s\",\n", program);
    // 新增字段，不改变旧 totals 的定义。make perf 只接受两侧精确对齐的记录。
    fprintf(fp, "  \"measurement\": { \"schema\": 1, \"window\": \"reset_release_to_exit\","
                " \"cycles\": %llu, \"retired_instructions\": %llu, \"ipc\": %.9f },\n",
            engine_cycles_, commit_nr_, ratio(commit_nr_, engine_cycles_));
    fprintf(fp, "  \"totals\": { \"cycles\": %llu, \"insts\": %llu, \"ipc\": %.4f, \"cpi\": %.2f },\n",
            cycles, insts, ratio(insts, cycles), ratio(cycles, insts));

    fprintf(fp, "  \"counters\": {\n");
    json_counters(fp, all);
    fprintf(fp, "  },\n");

    fprintf(fp, "  \"instruction_mix\": [\n");
    for (int i = 0; i < perfx::kInstClass; i++) {
        const u64 c = all[perfx::TOP_BASE + perfx::TOP_CLASS_CNT + i];
        const u64 y = all[perfx::TOP_BASE + perfx::TOP_CLASS_CYC + i];
        fprintf(fp, "    { \"class\": \"%s\", \"count\": %llu, \"count_pct\": %.2f,"
                    " \"cycles\": %llu, \"avg_cyc\": %.2f }%s\n",
                perfx::kInstClassNames[i], c, 100.0 * ratio(c, insts), y, ratio(y, c),
                (i + 1 < perfx::kInstClass) ? "," : "");
    }
    fprintf(fp, "  ],\n");

    // 派生量：文本里的人话（仲裁分解、每访问延迟）在 JSON 里也给一份，脚本不必重算
    fprintf(fp, "  \"derived\": {\n");
    fprintf(fp, "    \"no_fire_cycles\": %llu,\n", cycles - insts);
    fprintf(fp, "    \"ifu_fetch_cycles\": %llu,\n", fetch_cycles);
    fprintf(fp, "    \"avg_fetch_latency\": %.2f,\n", ratio(fetch_cycles, all[perfx::IFU_BASE + perfx::IFU_FETCH]));
    fprintf(fp, "    \"ifu_req_stall\": %llu,\n", all[perfx::IFU_BASE + perfx::IFU_REQ_STALL]);
    fprintf(fp, "    \"ic_arb_wait\": %llu,\n", ic_arb);
    fprintf(fp, "    \"ic_hit_rate\": %.2f,\n", 100.0 * ratio(ic_hit, ic_hit + ic_miss));
    fprintf(fp, "    \"ic_cbl_share\": %.2f,\n", 100.0 * ratio(ic_hit + ic_miss, ic_inst));
    // AMAT 三分量（延迟口径，见 §6.3）；分母为 0 时 ratio() 给 0.00，无缺失时 miss-pen 也记 0
    fprintf(fp, "    \"ic_amat\": %.2f,\n", ratio(cbl_lat, ic_hit + ic_miss));
    fprintf(fp, "    \"ic_hit_lat\": %.2f,\n", ratio(hit_lat_cyc, ic_hit));
    fprintf(fp, "    \"ic_miss_penalty\": %.2f,\n", ic_miss ? ratio(ic_tmt, ic_miss) : 0.0);
    // TMT（缺失总时间）：DSE 趋势指标，per-kinst 版本消掉程序长度差异
    fprintf(fp, "    \"ic_tmt\": %llu,\n", ic_tmt);
    fprintf(fp, "    \"ic_tmt_per_kinst\": %.2f,\n", ratio(1000 * ic_tmt, insts));
    fprintf(fp, "    \"ic_ar_wait\": %llu,\n", all[perfx::IC_BASE + perfx::IC_AR_CYC] - ic_axi);
    fprintf(fp, "    \"ic_r_wait\": %llu,\n", all[perfx::IC_BASE + perfx::IC_R_CYC] - ic_axi);
    fprintf(fp, "    \"lsu_rd_down_wait\": %llu,\n",
            all[perfx::LSU_BASE + perfx::LSU_AR_STALL] - all[perfx::TOP_BASE + perfx::TOP_LSU_RD_ARB_WAIT]);
    fprintf(fp, "    \"avg_load_latency\": %.2f,\n",
            ratio(all[perfx::LSU_BASE + perfx::LSU_LOAD_CYC], all[perfx::LSU_BASE + perfx::LSU_LOAD_CNT]));
    fprintf(fp, "    \"avg_store_latency\": %.2f,\n",
            ratio(all[perfx::LSU_BASE + perfx::LSU_STORE_CYC], all[perfx::LSU_BASE + perfx::LSU_STORE_CNT]));
    // 引擎独立采集结果，窗口与 RTL 一致。
    fprintf(fp, "    \"engine\": { \"commits\": %llu, \"rtl_fire\": %llu, \"first_cycle\": %llu,"
                " \"last_cycle\": %llu, \"avg_gap\": %.2f, \"non_sequential\": %llu }\n",
            commit_nr_, insts, first_commit_cycle_, last_commit_cycle_,
            ratio(last_commit_cycle_ - first_commit_cycle_, commit_nr_ - 1), flow_break_nr_);
    fprintf(fp, "  },\n");

    fprintf(fp, "  \"checks\": [\n");
    for (size_t i = 0; i < checks_.size(); i++) {
        const Check &c = checks_[i];
        fprintf(fp, "    { \"name\": \"%s\", \"ok\": %s, \"lhs\": %llu, \"rhs\": %llu }%s\n",
                c.name, c.ok ? "true" : "false", c.lhs, c.rhs, (i + 1 < checks_.size()) ? "," : "");
    }
    fprintf(fp, "  ]");

    // ROI 序列（P2.1）：每窗给"相对上一个快照的增量"，"这一段为什么慢"才有答案。
    // PERF_SNAP=0 时整个键不出现 —— 默认 JSON 与 P1 schema 完全一致（§12 风险 9）。
    if (!roi_.empty()) {
        fprintf(fp, ",\n  \"series\": [\n");
        for (size_t i = 0; i < roi_.size(); i++) {
            const View v{roi_[i].raw, i == 0 ? nullptr : &roi_[i - 1].raw};
            const u64 wc = v[perfx::TOP_BASE + perfx::TOP_CYCLE];
            const u64 wi = v[perfx::IFU_BASE + perfx::IFU_FIRE];
            fprintf(fp, "    { \"cycle\": %llu, \"window\": %llu, \"cycles\": %llu, \"insts\": %llu,"
                        " \"ipc\": %.4f, \"cpi\": %.2f, \"IFU\": {\n",
                    (unsigned long long)roi_[i].cycle, (unsigned long long)roi_[i].window, wc, wi,
                    ratio(wi, wc), ratio(wc, wi));
            bool first = true;
            for (size_t d = 0; d < perfx::kNrDescs; d++) {
                const perfx::Desc &desc = perfx::kDescs[d];
                if (strcmp(desc.module, "IFU") != 0) {
                    continue;
                }
                fprintf(fp, "%s        \"%s\": %llu", sep(first), desc.name, v[desc.idx]);
            }
            for (int b = 0; b < perfx::kHistBucket; b++) {   // 窗口内延迟分布（P2.2）
                fprintf(fp, "%s        \"hist_fetch_%s\": %llu", sep(first),
                        perfx::kHistBucketKeys[b], v[perfx::HIST_IFU_FETCH + b]);
            }
            fprintf(fp, "\n      },\n      \"LSU\": {\n");
            first = true;
            for (size_t d = 0; d < perfx::kNrDescs; d++) {
                const perfx::Desc &desc = perfx::kDescs[d];
                if (strcmp(desc.module, "LSU") != 0) {
                    continue;
                }
                fprintf(fp, "%s        \"%s\": %llu", sep(first), desc.name, v[desc.idx]);
            }
            for (int b = 0; b < perfx::kHistBucket; b++) {
                fprintf(fp, "%s        \"hist_load_%s\": %llu", sep(first),
                        perfx::kHistBucketKeys[b], v[perfx::HIST_LSU_LOAD + b]);
            }
            fprintf(fp, "\n      },\n      \"IC\": {\n");
            first = true;
            for (size_t d = 0; d < perfx::kNrDescs; d++) {
                const perfx::Desc &desc = perfx::kDescs[d];
                if (strcmp(desc.module, "IC") != 0) {
                    continue;
                }
                fprintf(fp, "%s        \"%s\": %llu", sep(first), desc.name, v[desc.idx]);
            }
            for (int b = 0; b < perfx::kHistBucket; b++) {   // 窗口内 AXI 事务延迟分布
                fprintf(fp, "%s        \"hist_axi_%s\": %llu", sep(first),
                        perfx::kHistBucketKeys[b], v[perfx::IC_BASE + perfx::IC_HIST_AXI + b]);
            }
            fprintf(fp, "\n      } }%s\n", (i + 1 < roi_.size()) ? "," : "");
        }
        fprintf(fp, "  ]");
    }
    fprintf(fp, "\n}\n");
}

// {"IFU": {...}, "LSU": {...}, "TOP": {...}, "IC": {...}}：标量行来自描述符表；块内数组（region/class/hist）逐个追加
void Perf::json_counters(FILE *fp, const View &v) const {
    static const char *const kModules[4] = {"IFU", "LSU", "TOP", "IC"};
    for (int m = 0; m < 4; m++) {
        fprintf(fp, "    \"%s\": {\n", kModules[m]);
        bool first = true;
        for (size_t i = 0; i < perfx::kNrDescs; i++) {
            const perfx::Desc &d = perfx::kDescs[i];
            if (strcmp(d.module, kModules[m]) != 0) {
                continue;
            }
            fprintf(fp, "%s      \"%s\": %llu", sep(first), d.name, v[d.idx]);
        }
        if (strcmp(kModules[m], "IFU") == 0) {                    // IFU：区域数组 + 取指延迟直方图
            json_region(fp, v, kModules[m], 6);
            json_hist(fp, v, perfx::HIST_IFU_FETCH, "hist_fetch", 6);
        } else if (strcmp(kModules[m], "LSU") == 0) {             // LSU：区域数组 + load 延迟直方图
            json_region(fp, v, kModules[m], 6);
            json_hist(fp, v, perfx::HIST_LSU_LOAD, "hist_load", 6);
        } else if (strcmp(kModules[m], "IC") == 0) {              // IC：只有 AXI 事务延迟直方图
            json_hist(fp, v, perfx::IC_BASE + perfx::IC_HIST_AXI, "hist_axi", 6);
        } else {                                                  // TOP：两张分类表
            fprintf(fp, "%s      \"class_cnt\": {\n", sep(first));
            bool f2 = true;
            for (int i = 0; i < perfx::kInstClass; i++) {
                fprintf(fp, "%s        \"%s\": %llu", sep(f2), perfx::kInstClassNames[i],
                        v[perfx::TOP_BASE + perfx::TOP_CLASS_CNT + i]);
            }
            fprintf(fp, "\n      },\n      \"class_cyc\": {\n");
            f2 = true;
            for (int i = 0; i < perfx::kInstClass; i++) {
                fprintf(fp, "%s        \"%s\": %llu", sep(f2), perfx::kInstClassNames[i],
                        v[perfx::TOP_BASE + perfx::TOP_CLASS_CYC + i]);
            }
            fprintf(fp, "\n      }");
        }
        fprintf(fp, "\n    }%s\n", (m < 3) ? "," : "");
    }
}

// 区域数组：IFU 给 fetch_cnt/fetch_cyc，LSU 给 load/store 的 cnt+cyc。行数固定 = kRegion（8 区域也一样全给）
void Perf::json_region(FILE *fp, const View &v, const char *module, int indent) const {
    const bool ifu = (strcmp(module, "IFU") == 0);
    fprintf(fp, ",\n%*s\"region\": {\n", indent, "");   // 调用点恒有 ≥1 个标量成员在前，前导逗号安全
    bool first = true;
    for (int i = 0; i < perfx::kRegion; i++) {
        if (ifu) {
            fprintf(fp, "%s%*s\"%s\": { \"fetch_cnt\": %llu, \"fetch_cyc\": %llu }", sep(first),
                    indent + 2, "", perfx::kRegionNames[i], v[perfx::IFU_BASE + perfx::IFU_RGN_CNT + i],
                    v[perfx::IFU_BASE + perfx::IFU_RGN_CYC + i]);
        } else {
            fprintf(fp, "%s%*s\"%s\": { \"load_cnt\": %llu, \"load_cyc\": %llu, \"store_cnt\": %llu,"
                        " \"store_cyc\": %llu }", sep(first), indent + 2, "", perfx::kRegionNames[i],
                    v[perfx::LSU_BASE + perfx::LSU_LD_RGN_CNT + i], v[perfx::LSU_BASE + perfx::LSU_LD_RGN_CYC + i],
                    v[perfx::LSU_BASE + perfx::LSU_ST_RGN_CNT + i], v[perfx::LSU_BASE + perfx::LSU_ST_RGN_CYC + i]);
        }
    }
    fprintf(fp, "\n%*s}", indent, "");
}

// 延迟直方图（P2.2）：键名用 kHistBucketKeys（符号不进键名）；"n" = 该组总访问数（== 恒等式 13/14/18 的 lhs）
void Perf::json_hist(FILE *fp, const View &v, int base, const char *key, int indent) const {
    u64 n = 0;
    for (int i = 0; i < perfx::kHistBucket; i++) {
        n += v[base + i];
    }
    fprintf(fp, ",\n%*s\"%s\": {\n", indent, "", key);
    fprintf(fp, "%*s\"n\": %llu", indent + 2, "", n);
    for (int i = 0; i < perfx::kHistBucket; i++) {
        fprintf(fp, ",\n%*s\"%s\": %llu", indent + 2, "", perfx::kHistBucketKeys[i], v[base + i]);
    }
    fprintf(fp, "\n%*s}", indent, "");
}


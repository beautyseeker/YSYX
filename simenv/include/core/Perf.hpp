#pragma once
// =============================================================================
// Perf.hpp —— 性能数据的「模型 + 派生 + 呈现 + 校验」
// =============================================================================
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

class IDut;
struct PerfConfig;
using std::vector;

// perfx：与 npc/vsrc/core/perf_pkg.sv 一一对应的索引镜像（人工同步 + 三道防线，§5.4）
namespace perfx {

// 平台差异只在这里分支（PLATFORM_SOC 由 Makefile 注入）
#if defined(PLATFORM_SOC)
constexpr int kRegion = 8;
#else
constexpr int kRegion = 4;
#endif
constexpr int      kInstClass  = 11;
constexpr int      kHistBucket = 8;   // 延迟直方图桶数（桶 b = b+1 拍，末桶 = ">=8"）
constexpr int      kHdr        = 2;
constexpr uint32_t kAbiVersion = 3;   // == PERF_ABI_VERSION（v3 = IFU 改测 Icache 握手 + 追加 IC 块）

// 指令分类序号：顺序必须等于 perf_pkg.sv 的 inst_class_e
constexpr int ICLASS_ALU_R = 0, ICLASS_ALU_I = 1, ICLASS_UPPER = 2, ICLASS_LOAD = 3,
              ICLASS_STORE = 4, ICLASS_BRANCH = 5, ICLASS_JAL = 6, ICLASS_JALR = 7,
              ICLASS_CSR = 8, ICLASS_SYSTEM = 9, ICLASS_OTHER = 10;

constexpr int HDR_ABI = 0, HDR_NR = 1;

constexpr int IFU_BASE = kHdr;
constexpr int IFU_REQ_STALL = 0, IFU_REQ_HS = 1, IFU_RESP_STALL = 2, IFU_FETCH = 3,
              IFU_HOLD_STALL = 4, IFU_FIRE = 5,
              IFU_RGN_CNT = 6, IFU_RGN_CYC = 6 + kRegion,
              IFU_NR_CNT  = 6 + 2 * kRegion;

constexpr int LSU_BASE = IFU_BASE + IFU_NR_CNT;
constexpr int LSU_LOAD_CNT = 0, LSU_LOAD_CYC = 1, LSU_AR_STALL = 2, LSU_R_STALL = 3,
              LSU_STORE_CNT = 4, LSU_STORE_CYC = 5, LSU_AW_W_CYC = 6, LSU_B_STALL = 7,
              LSU_LD_RGN_CNT = 8,                 LSU_LD_RGN_CYC = 8 +     kRegion,
              LSU_ST_RGN_CNT = 8 + 2 * kRegion,   LSU_ST_RGN_CYC = 8 + 3 * kRegion,
              LSU_NR_CNT     = 8 + 4 * kRegion;

constexpr int TOP_BASE = LSU_BASE + LSU_NR_CNT;
constexpr int TOP_CYCLE = 0, TOP_GAP = 1, TOP_EXU_DONE = 2, TOP_BRANCH_TAKEN = 3,
              TOP_IC_ARB_WAIT = 4, TOP_LSU_RD_ARB_WAIT = 5, TOP_LSU_WR_ARB_WAIT = 6,
              TOP_CLASS_CNT = 7, TOP_CLASS_CYC = 7 + kInstClass,
              // 报告时刻的活信号：IFU 在 HOLD / 在 WAIT_RD（两条校验要用）
              TOP_LIVE_IFU_VALID    = 7 + 2 * kInstClass,
              TOP_LIVE_IFU_INFLIGHT = 8 + 2 * kInstClass,
              TOP_NR_CNT = 9 + 2 * kInstClass;

// HIST（P2.2）：追加在末尾的两段延迟直方图（既有块索引不动，见 §8 的硬规矩）
constexpr int HIST_BASE      = TOP_BASE + TOP_NR_CNT;
constexpr int HIST_IFU_FETCH = HIST_BASE;                    // IFU 请求握手 → 响应握手
constexpr int HIST_LSU_LOAD  = HIST_BASE + kHistBucket;      // LSU AR 握手 → R 回来
constexpr int HIST_NR_CNT    = 2 * kHistBucket;

// IC（v3）：命中/缺失/直通 + 五态分解 + AXI 事务延迟
// 注意：IC_* 全是**块内序号**，读 flat 时要 `IC_BASE + IC_*`（HIST_* 那几个才是绝对地址）
constexpr int IC_BASE = HIST_BASE + HIST_NR_CNT;
constexpr int IC_INST_CNT = 0, IC_HIT_CNT = 1, IC_MISS_CNT = 2, IC_BYPASS_CNT = 3,
              IC_IDLE_CYC = 4, IC_LOOKUP_CYC = 5, IC_AR_CYC = 6, IC_R_CYC = 7, IC_RESP_CYC = 8,
              IC_CBL_CYC = 9, IC_HIT_CYC = 10, IC_BYPASS_CYC = 11,   // 拍数按访问类别归属（AMAT 分子）
              IC_RESP_CBL_CYC = 12, IC_RESP_HIT_CYC = 13,            // RESP 中纯等消费端的拍数（剔除）
              IC_HIST_AXI = 14,
              // TMT = 缺失次数 x 缺失代价（miss 等后端的拍数）；追加在块末尾，既有索引不动
              IC_MISS_STALL_CYC = 14 + kHistBucket, IC_NR_CNT = 15 + kHistBucket;

constexpr size_t kExpectedCount = IC_BASE + IC_NR_CNT;   // == PERF_NR_CNT

// 防线 1/3：编译期自检（同平台内算术自洽）
static_assert(kHdr == 2, "perf header must be 2 words (perf_pkg.sv PERF_HDR_WORDS)");
static_assert(kExpectedCount == (kHdr + IFU_NR_CNT + LSU_NR_CNT + TOP_NR_CNT + HIST_NR_CNT + IC_NR_CNT),
              "perf block layout drift");

// 描述符表：加指标 = 加一行；报告/JSON 只遍历它（块内数组按 module+名字表生成）
struct Desc {
    const char *module;   // "IFU" / "LSU" / "TOP"
    const char *name;
    const char *unit;     // "cycles"（越小越好）/ "count"
    int         idx;      // perf_flat 下标
};
extern const Desc   kDescs[];
extern const size_t kNrDescs;
extern const char  *const kInstClassNames[kInstClass];   // 顺序 == inst_class_e
extern const char  *const kRegionNames[kRegion];         // 顺序 == perf_region_e
extern const char  *const kHistBucketNames[kHistBucket]; // 桶 0..7 == 延迟 1..7 / >=8（文本报告）
extern const char  *const kHistBucketKeys[kHistBucket];  // 同一分桶的 JSON 键名（b1..b7 / ge8）

}  // namespace perfx

class Perf {
public:
    void bind(IDut &dut);             // 记下 perf_count()；0 = 该构建没编 perf（安静降级）
    void configure(const PerfConfig &cfg);   // 运行期打印开关（只影响呈现，不影响采集）
    void reset();                     // 引擎 reset()：快照 + ROI + 提交级派生一起重来
    void capture();                   // 读回快照 + 校验 ABI/长度 + 算 14 条恒等式（只算一次）
    void report(FILE *fp) const;      // 人类可读文本（按 PERF_DETAIL 分级）
    void dump_json(FILE *fp, const char *program) const;   // 机器可读（schema 见 §6.2；一旦发布即对外契约）
    bool checks_ok() const { return checks_ok_; }
    bool enabled() const { return count_ != 0; }

    // 提交级派生（P1.3）：由 PerfObserver 在退休拍喂（每条退休指令一次）。
    // 与 RTL 使用相同的 CPU 复位释放窗口；make perf 会交叉核对两侧计数。
    void on_commit(uint64_t cycle_nr, uint32_t inst, uint32_t pc, uint32_t pc_next);
    // ROI 快照（P2.1）：由 PerfObserver 每 PERF_SNAP 个周期喂一次
    void on_cycle(uint64_t cycle_nr);

private:
    using u64 = unsigned long long;
    // 命名的取值器：唯一允许碰 raw_ 的地方（check() 读起来像 RTL 的表达式）
    u64 at(int idx) const { return raw_[idx]; }
    u64 ifu(int k) const { return raw_[perfx::IFU_BASE + k]; }
    u64 lsu(int k) const { return raw_[perfx::LSU_BASE + k]; }
    u64 top(int k) const { return raw_[perfx::TOP_BASE + k]; }
    u64 ic(int k) const  { return raw_[perfx::IC_BASE + k]; }

    struct Check { const char *name; bool ok; u64 lhs, rhs; };
    struct Roi   { uint64_t cycle, window; vector<uint64_t> raw; };

    // 差值视图：单点采样 = 以 0 为基准（View{raw_, nullptr}）；ROI 窗口 = 上一个快照为基准
    struct View {
        const vector<uint64_t> &cur;
        const vector<uint64_t> *base;
        u64 operator[](int idx) const {
            return base != nullptr ? cur[idx] - (*base)[idx] : cur[idx];
        }
    };

    void run_checks();
    void print_module(FILE *fp, const char *module, const View &v) const;   // 标量行（描述符驱动）
    void print_regions(FILE *fp, const char *module, const View &v) const;  // 区域数组（零行抑制）
    void print_hist(FILE *fp, const char *label, int base, const View &v) const;
    void print_engine(FILE *fp) const;   // 引擎口径：只看最终快照，不随 ROI 窗口变化
    void json_counters(FILE *fp, const View &v) const;   // {"IFU": {...}, "LSU": {...}, ...}
    void json_region(FILE *fp, const View &v, const char *module, int indent) const;
    void json_hist(FILE *fp, const View &v, int base, const char *key, int indent) const;

    vector<uint64_t> raw_;
    vector<Check>    checks_;
    vector<Roi>      roi_;
    IDut  *dut_       = nullptr;
    size_t count_     = 0;         // dut->perf_count()；0 = perf 没编进 RTL
    bool   checks_ok_ = true;
    int    detail_    = 1;
    uint64_t snap_interval_ = 0;
    u64 engine_cycles_ = 0;   // 从复位释放到报告，与 on_commit 使用相同的窗口

    // 提交级累加器（P1.3）
    u64 commit_nr_ = 0, commit_cycle_sum_ = 0;
    u64 first_commit_cycle_ = 0, last_commit_cycle_ = 0;
    u64 flow_break_nr_ = 0;   // pc_next != pc + 4（含 JAL/JALR）
};

// Metadata-only, streaming RV32 instruction-cache simulator.
#include <charconv>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

struct Config {
  uint32_t block = 4, lines = 32, ways = 1;
  std::string policy = "rr", cacheable = "soc", trace;
  double penalty = 0;
  bool has_penalty = false, json = false;
};

static uint32_t number(const std::string &s) {
  uint32_t n = 0;
  auto r = std::from_chars(s.data(), s.data() + s.size(), n);
  if (r.ec != std::errc() || r.ptr != s.data() + s.size() || n == 0)
    throw std::runtime_error("expected a positive decimal integer: " + s);
  return n;
}

static bool power2(uint32_t n) { return n && !(n & (n - 1)); }

static Config parse(int argc, char **argv) {
  Config c;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto value = [&]() -> std::string {
      if (++i == argc) throw std::runtime_error("missing value for " + a);
      return argv[i];
    };
    if (a == "--block-size") c.block = number(value());
    else if (a == "--lines") c.lines = number(value());
    else if (a == "--ways") c.ways = number(value());
    else if (a == "--policy") c.policy = value();
    else if (a == "--cacheable") c.cacheable = value();
    else if (a == "--miss-penalty") {
      auto s = value();
      size_t end = 0;
      c.penalty = std::stod(s, &end);
      if (end != s.size() || !std::isfinite(c.penalty) || c.penalty < 0)
        throw std::runtime_error("miss penalty must be finite and nonnegative");
      c.has_penalty = true;
    } else if (a == "--json") c.json = true;
    else if (a == "--help" || a == "-h") {
      std::cout << "Usage: cachesim [options] TRACE|-\n"
        "  --block-size N     bytes per line (default 4)\n"
        "  --lines N          total lines, not sets (default 32)\n"
        "  --ways N           associativity (default 1)\n"
        "  --policy rr|lru    replacement (default rr, matches RTL)\n"
        "  --cacheable soc|all  soc: 0x2/0x3 windows + SDRAM [0xa0000000,0xa8000000)\n"
        "  --miss-penalty N   measured average extra cycles per miss\n"
        "  --json             machine-readable result on stdout\n"
        "TRACE: one 4-byte-aligned RV32 PC in hex per line; optional 0x, # comments.\n";
      std::exit(0);
    } else if (a == "-" || (!a.empty() && a[0] != '-')) {
      if (!c.trace.empty()) throw std::runtime_error("only one trace is accepted");
      c.trace = a;
    } else throw std::runtime_error("unknown option: " + a);
  }
  if (c.trace.empty()) throw std::runtime_error("missing TRACE (see --help)");
  if (!power2(c.block) || c.block < 4 || c.ways > c.lines ||
      c.lines % c.ways || !power2(c.lines / c.ways) ||
      uint64_t(c.lines) * c.block > (uint64_t(1) << 32))
    throw std::runtime_error("require power-of-two block >= 4, lines divisible by ways, "
                             "power-of-two sets and capacity <= 4 GiB");
  if (c.policy != "rr" && c.policy != "lru") throw std::runtime_error("policy must be rr or lru");
  if (c.cacheable != "soc" && c.cacheable != "all") throw std::runtime_error("cacheable must be soc or all");
  return c;
}

struct Line { uint32_t tag = 0; bool valid = false; uint64_t used = 0; };
struct Counts { uint64_t inst = 0, hit = 0, miss = 0, bypass = 0; };

// Match Icache.sv::is_cacheable, including the exclusive SDRAM upper bound.
static bool soc_cacheable(uint32_t pc) {
  return (pc >> 28) == 2 || (pc >> 28) == 3 ||
         (pc >= 0xa0000000u && pc < 0xa8000000u);
}

class Cache {
  const Config &c;
  uint32_t sets;
  std::vector<Line> lines;
  std::vector<uint32_t> repl;
public:
  Counts count;
  explicit Cache(const Config &cfg)
      : c(cfg), sets(c.lines / c.ways), lines(c.lines), repl(sets, 0) {}

  void access(uint32_t pc) {
    ++count.inst;
    if (c.cacheable == "soc" && !soc_cacheable(pc)) {
      ++count.bypass;
      return;  // A bypass neither allocates nor updates replacement state.
    }
    uint32_t block = pc / c.block, set = block % sets, tag = block / sets;
    Line *group = &lines[size_t(set) * c.ways];
    uint32_t victim = repl[set];
    bool invalid = false;
    for (uint32_t w = 0; w < c.ways; ++w) {
      if (group[w].valid && group[w].tag == tag) {
        ++count.hit;
        group[w].used = count.inst;
        return;
      }
      if (!group[w].valid && !invalid) { victim = w; invalid = true; }
    }
    if (!invalid && c.policy == "lru") {
      victim = 0;
      for (uint32_t w = 1; w < c.ways; ++w)
        if (group[w].used < group[victim].used) victim = w;
    }
    ++count.miss;
    group[victim] = {tag, true, count.inst};
    // RTL: first invalid way wins; advance from the actual filled way, only on miss.
    repl[set] = (victim + 1) % c.ways;
  }
};

static void replay(std::istream &in, Cache &cache) {
  std::string line;
  uint64_t row = 0;
  while (std::getline(in, line)) {
    ++row;
    auto comment = line.find('#');
    if (comment != std::string::npos) line.resize(comment);
    auto begin = line.find_first_not_of(" \t\r");
    if (begin == std::string::npos) continue;
    auto end = line.find_last_not_of(" \t\r") + 1;
    if (line.compare(begin, 2, "0x") == 0 || line.compare(begin, 2, "0X") == 0) begin += 2;
    uint32_t pc = 0;
    auto r = std::from_chars(line.data() + begin, line.data() + end, pc, 16);
    if (r.ec != std::errc() || r.ptr != line.data() + end || (pc & 3))
      throw std::runtime_error("invalid RV32 PC at trace line " + std::to_string(row));
    cache.access(pc);
  }
  if (in.bad()) throw std::runtime_error("trace read failed");
}

int main(int argc, char **argv) {
  try {
    auto c = parse(argc, argv);
    Cache cache(c);
    std::ifstream file;
    if (c.trace != "-") {
      file.open(c.trace);
      if (!file) throw std::runtime_error("cannot open trace: " + c.trace);
    }
    replay(c.trace == "-" ? std::cin : file, cache);
    auto n = cache.count;
    double rate = n.hit + n.miss ? double(n.miss) / (n.hit + n.miss) : 0;
    double tmt = n.miss * c.penalty;
    if (!std::isfinite(tmt)) throw std::runtime_error("TMT overflow");
    std::cout << std::setprecision(17);
    if (c.json) {
      std::cout << "{\"config\":{\"block_size\":" << c.block << ",\"lines\":" << c.lines
        << ",\"ways\":" << c.ways << ",\"sets\":" << c.lines / c.ways
        << ",\"capacity_bytes\":" << uint64_t(c.block) * c.lines
        << ",\"policy\":\"" << c.policy << "\",\"cacheable\":\"" << c.cacheable
        << "\"},\"counters\":{\"IC\":{\"inst_cnt\":" << n.inst << ",\"hit_cnt\":" << n.hit
        << ",\"miss_cnt\":" << n.miss << ",\"bypass_cnt\":" << n.bypass
        << "}},\"miss_rate\":" << rate << ",\"miss_penalty\":";
      if (c.has_penalty) std::cout << c.penalty; else std::cout << "null";
      std::cout << ",\"estimated_tmt_cycles\":";
      if (c.has_penalty) std::cout << tmt; else std::cout << "null";
      std::cout << "}\n";
    } else {
      std::cout << "block_size=" << c.block << " lines=" << c.lines << " ways=" << c.ways
        << " sets=" << c.lines / c.ways << " policy=" << c.policy << " cacheable=" << c.cacheable
        << "\ninst_cnt=" << n.inst << " hit_cnt=" << n.hit << " miss_cnt=" << n.miss
        << " bypass_cnt=" << n.bypass << "\nmiss_rate=" << rate << '\n';
      if (c.has_penalty) std::cout << "miss_penalty=" << c.penalty << " estimated_tmt_cycles=" << tmt << '\n';
      else std::cout << "estimated_tmt_cycles=unavailable (supply --miss-penalty)\n";
    }
    if (!std::cout) throw std::runtime_error("result write failed");
  } catch (const std::exception &e) {
    std::cerr << "cachesim: " << e.what() << '\n';
    return 1;
  }
}

# 后端 7 天复习计划（Final Code Review）

> 目标版本：当前 `main`（2026-11-05，`a8dc191`，510 MHz / IPC 1.105 / 32.6k µm² 高性能 profile）。
> 结构参照：P1 `0d6e07f`（单发射）和 P2 `a95a938`（双发射雏形）。
> 复习原则：**理解“在干什么、为什么要这么干”，不背每一行**。第一遍只建立
> 模块边界、数据流、正确性机制和优化动机；第二遍再按 code review 问题深挖。
>
> 后端归属：`backend_ooo`、`issue_queue`、`prf`、`cdb`、`alu`、`divider`、
> `lsu`、`lsq`、`mem_subsystem`、`axi_mem_if`。前端/ROB 只复习接口与交互。

---

## 总览

| Day | 主题 | 主要文件 | 当天产出 | 预计 |
| --- | --- | --- | --- | ---: |
| 1 | 后端总览、接口、`backend_ooo` 顶层 | `backend_ooo.sv`、`if_defs.sv`、`cpu_config.sv`、`student_top_ooo.sv` | `day1_review.md`：能画图并解释后端边界/流水/关键信号 | 4–5h |
| 2 | IQ、PRF、CDB、唤醒/选择/旁路 | `issue_queue.sv`、`prf.sv`、`cdb.sv` | `day2_review.md`：能解释双发射怎么选、怎么唤醒、hint 是什么 | 5h |
| 3 | ALU、乘法器、divider、执行缓冲、complete/branch | `alu.sv`、`divider.sv`、`backend_ooo` 执行部分 | `day3_review.md`：能解释 a0/a1、结果缓冲、分支/complete、squash | 5h |
| 4 | load 路径、LSU、LSQ 查询/前递 | `lsu.sv`、`lsq.sv` | `day4_review.md`：能解释 load 从 IQ 到 CDB 的完整生命周期 | 5h |
| 5 | store 路径、commit/drain、store data capture、读 cache | `lsu.sv`、`lsq.sv` | `day5_review.md`：能解释 store 什么时后写内存、如何保序、读 cache 一致性 | 5h |
| 6 | 存储子系统、AXI、line cache/D$、top 集成 | `mem_subsystem.sv`、`axi_mem_if.sv`、`student_top_ooo.sv` | `day6_review.md`：能解释 I$/D$/line cache/多 outstanding 与 backpressure | 5h |
| 7 | 全后端串讲、PPA/时序、测试、模拟 CR | 全部后端 + `docs/perf-log.md` | `day7_review.md`：一张总图和 20 个 CR 问答 | 5h |

每天建议节奏：先 20 分钟画当天模块图 → 60–90 分钟读代码 → 30 分钟
对照 P1/P2 看“为什么变复杂” → 30 分钟写自测问答。不要从最长 always_comb
第一行开始读。

---

## Day 1：后端总览与 `backend_ooo` 顶层

**目标**：知道后端有哪些模块、边界在哪、一条指令怎么从 dispatch 走到
CDB/complete；能解释 skid/tail、a0/a1、双 CDB、complete FIFO、squash 和
backend_ready 的作用。暂不深入 IQ 选择、LSQ 查询、line cache。

**读**：
- `verilog/cpu_config.sv`：W / ROB / PRF / IQ / CDB / LSQ 默认值。
- `verilog/if_defs.sv`：dispatch/commit/cdb/complete/br_update/squash 字段。
- `verilog/backend_ooo.sv`：端口、skid/tail、a0/a1、四个 CDB 源、complete FIFO。
- `verilog/student_top_ooo.sv`：backend 例化的 feature 参数。
- 可选对照：P1 `backend_ooo.sv`（681 行）和 P2 版本；只看结构差异。

**能回答**：
- 为什么 backend_ready 只和 tail 有关？skid/tail 各解决什么问题？
- 为什么 load/store 不进入 a0/a1，而直接去 LSU？
- a0/a1 是寄存器堆吗？它们和 ALU0/ALU1 是什么关系？
- 为什么有 4 个 CDB 源、2 条 CDB？lane1 为什么只允许普通 ALU？
- complete 从哪里产生？为什么 P1 一根 mux，现在要 FIFO？
- squash 来了以后，a0/a1、结果缓冲、divider、complete、IQ/LSU 分别怎么办？
- 哪些是正确性机制，哪些只是频率/IPC 的 hint/旁路？

---

## Day 2：IQ / PRF / CDB（发射、唤醒、选择）

**目标**：理解“每拍最多两条”到底怎么选出来、源 ready 怎么维持、
CDB/complete 如何唤醒、lane0/lane1 的限制、predecoded PRF 与 hint。

**读**：
- `issue_queue.sv`：表项、年龄矩阵、cand_issue/prefill、lane0/lane1 选择、
  `LANE1_ALU_ONLY`、`LANE0_*_LOOKAHEAD`、`REUSE_ISSUED_SLOTS`、
  `RETIRE_STORE_PREFILL`。
- `prf.sv`：2W 读口、R 写口、`PREDECODED_READS`、banked read。
- `cdb.sv`：N 个源、R 条 lane、轮转、`PRIORITY_ALU0`、`hint_ready_mask`、
  `cdb_compute_hint`、`cdb_source_ready_hint`。
- `backend_ooo` 中 IQ/PRF/CDB 的例化与 lookahead 参数。

**能回答**：
- 年龄矩阵怎么保证“选最老 ready”，为什么不直接用 32-bit seq 比较？
- lane0 为什么可以 mem/div/branch，lane1 只能 ALU？这简化了哪些资源？
- `cand_issue` 和 `cand_prefill` 的区别？address-only store 为什么存在？
- `hint_ready_mask` 和 `cdb_src_ready` 有什么区别？hint 错了会怎样？
- 预译码 PRF 读口解决什么时序问题？为什么只有 4 个口预译码？
- 同拍 CDB 唤醒 + dispatch 写入的旁路为什么必须存在？

---

## Day 3：执行数据通路、结果、complete、分支、squash

**目标**：理解 ALU0/ALU1/divider 如何执行、结果如何进 CDB、无值完成和
分支如何回 ROB、squash 如何过滤年轻结果。

**读**：
- `alu.sv`：RV32I + M、Booth-Wallace、ENABLE_DIV=0、稀疏前缀进位。
- `divider.sv`：多周期 FSM、边界语义、busy/done。
- `backend_ooo`：`a0_issue/a1_issue`、`alu_valid_q/alu1_valid_q/div_valid_q`、
  `br_issue`、`br_valid_q`、`be_complete_valid_q`、`cf_*` FIFO。
- `rob.sv` 的 `br_update` 消费和恢复接口（只看接口，不看前端细节）。

**能回答**：
- 为什么 ALU 里还留乘法器，但 DIV/REM 走 divider？`ENABLE_DIV=0` 省了什么？
- Booth-Wallace 的 signedness 怎么处理？乘积低/高位分别给谁？
- a0 为什么能执行 branch/div，a1 只能 ALU？哪些结果走 CDB，哪些走 complete？
- `br_update` 是寄存还是组合？ROB 在什么条件下判 mispredict？
- squash 时哪些结果缓冲要清？为什么结果要带 `seq`？
- `complete` FIFO 的 push/pop/squash/discard 语义？

---

## Day 4：load 路径与 LSQ 查询/前递

**目标**：把一条 load 从 IQ 发射到 CDB 写回的每一步讲清楚，理解
pending load 槽、q/r 查询级、LSQ 快照、forwarding、读 cache 和 squash。

**读**：
- `lsu.sv`：`lp_*` 待执行 load 槽、年龄树、`q_*`/`r_*`、`query_*`、
  `ld_fwd`、`dc_hit`、`md_*`/`rq_*`、`response_bypass`。
- `lsq.sv`：load ordering query、`query_unknown/match/full`、
  forwarding 选择、`PAIRWISE_AGE`、snapshot。
- `lsu.sv` 的 `gen_read_cache`（小 D$，可选）。

**能回答**：
- 为什么 load 待执行表按 `lsq_id` 而不是 FIFO？不这样会死锁在哪？
- q/r 两级解决什么？LSQ snapshot 为什么不能只存 slot id？
- load 什么时候被更老 store 阻塞？什么情况可以 forwarding？
- load miss/hit/forward/illegal 分别走哪条结果路径？
- `response_bypass` 为什么能降延迟？什么条件不能用？
- 读 cache 的 miss 为什么不能阻塞其他 load？

---

## Day 5：store 路径、commit/drain、store buffer/读 cache 一致性

**目标**：理解 store 从 issue/complete 到 commit/drain 的完整生命周期，
为什么 store 不能提前写内存，为什么要有 address-only prefill、数据捕获、
ordered commit、sent FIFO 和 read cache 失效。

**读**：
- `lsu.sv`：`store_issue/store_addr_issue`、`prefill_*`、`st_inv_*`。
- `lsq.sv`：`committed/sent`、drain tree、`ORDERED_STORE_COMMIT`、
  `sent_fifo`、`data_known/data_raw`、`STORE_DATA_CAPTURE`、读 cache 维护。
- 前端 `rob/commit` 的 `is_store/lsq_id` 字段（只看接口）。

**能回答**：
- store 什么时候产生 complete？complete 等于写内存完成吗？
- 为什么 store 要等 commit 才能 drain？如果提前写会破坏什么？
- address-only prefill 解决什么？数据晚到怎么办？
- ordered store commit 解决什么乱序问题？sent FIFO 有什么作用？
- store 与 load 同地址时如何保序？read cache 如何不读到旧数据？
- squash 能不能清掉已发送/已提交 store？为什么？

---

## Day 6：存储子系统、AXI、line cache/D$、top 集成

**目标**：理解 mem_subsystem 的客户/owner 仲裁、多 outstanding AXI、
I$ 双 refill、32B line cache/D$、store write-through/维护，以及 top 如何
选择默认/高性能配置。

**读**：
- `mem_subsystem.sv`：`mem_subsystem_raw`、`IF_LINE_BUFFER`、owner FIFO、
  `load_line_cache`。
- `axi_mem_if.sv`：rd/wr 队列、信用、AR/AW/W/R/B。
- `student_top_ooo.sv`：`CPU_LINE_CACHE_ENABLE`、`CPU_DCACHE_ENABLE`、
  backend feature 参数、队列深度。
- `docs/perf-log.md` 当前 510 MHz 高性能 profile。

**能回答**：
- I$/D$/line cache/AXI 的层次关系？谁和谁竞争同一条 AXI？
- owner FIFO 为什么能正确路由多 outstanding 响应？
- line cache 的 2 个 fill、8 word burst、有序队列怎么工作？
- store 如何维护 line cache（写通/失效/poison fill）？
- 默认配置和 510 MHz profile 差哪些宏？为什么默认不全部打开？
- 多 outstanding 对 load/store/refill 的 backpressure 有什么影响？

---

## Day 7：全后端串讲、PPA、测试、模拟 CR

**目标**：不看书能画总图，能解释每个优化“为什么存在、正确性靠什么、
代价是什么”，准备 code review 问答。

**内容**：
- 一条 ALU、load、store、branch mispredict 的完整生命周期重讲一遍。
- P1 → P2 → current 的演进表：每个复杂度是哪个性能问题逼出来的。
- 时序/面积：关键路径、为什么加 a0/a1、预译码、hint、Booth、line cache。
- 测试：官方 19/19、perf 六项、run_all、参数配置、synthesis。
- 20 个模拟 CR 问题（为什么双发射、为什么 lane1 限制、为什么 store 不
  提前写、为什么 line cache、为什么 hint 不参与正确性等）。
- 列出仍不熟的点，第二遍只补这些。

---

## 使用方式

- 每天新建 `dayN_review.md`，只写：模块图、关键信号、3 个“为什么”、
  5 个自测问答。不要抄代码。
- 遇到优化逻辑先问三件事：**它解决什么性能问题？不改变什么正确性语义？
  如果去掉会怎样？** 这比记住 always_comb 的每一行有用。
- 需要对照时再看 P1/P2 worktree：
  - P1：`../RISC-V-CPU-2026-p1`，单发射、简单 LSU/LSQ、无 D$。
  - P2：`../RISC-V-CPU-2026-p2`，双发射/双取指，但还没有 hint/line cache。
- 最终 CR 可能问“为什么这么设计”，所以每天至少准备一个“为什么”的答案。

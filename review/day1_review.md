# Day 1 复习：后端总览、接口与 `backend_ooo` 顶层

> 目标版本：当前 `main`（2026-11-05，`a8dc191`，高性能 profile 510 MHz /
> IPC 1.105 / 32.6k µm²）。
>
> 今天只建立“后端是什么、边界在哪、一条指令怎么走”的骨架。不要试图
> 逐行理解 IQ 选择、LSQ 查询和 line cache；那些是 Day 2–6。
>
> 完成后你应该能：
> 1. 不看书画出后端 block diagram；
> 2. 解释 `dispatch/commit/cdb/complete/br_update/squash/backend_ready`
>    各自的语义；
> 3. 解释 `skid/tail`、`a0/a1`、双 CDB、complete FIFO 为什么存在；
> 4. 分清哪些是正确性机制，哪些只是频率/IPC 的 hint/旁路。

---

## 0. 先分清五个“宽度”

这是读后端最容易混的地方：

| 名字 | 当前值 | 含义 |
| --- | ---: | --- |
| `W` / `CPU_ISSUE_WIDTH` | 2 | 前端/rename/ROB 每拍可 dispatch/commit 的 lane 数 |
| `IW`（`issue_queue` 的） | 2 | IQ 每拍最多选多少条发射 |
| `R` / `CPU_CDB_NUM` | 2 | CDB 条数，每拍最多广播两个结果 |
| ALU 数 | 2 | `u_alu`（ALU0）+ `u_alu1`（ALU1） |
| LSU 端口 | 1 | load/store 共用一个 LSU 执行端口 |

当前默认配置是面积优先：`W=2, ROB=16, PRF=48, IQ=8, LSQ=16, CDB=2`，
D$ 和 line cache 关闭；高性能 profile 是 `ROB=32, PRF=64`，并打开小读
cache + 16 KiB line cache。**后端代码本身不因这两个 profile 改变**，只是
参数和 top 的 cache 开关不同。

另一个容易混的点：

- **`a0` / `a1` 不是架构寄存器，也不是 PRF**，而是后端执行前的
  **单表项执行缓冲**（staging register）。
- `a0` = Lane0 的非访存执行缓冲；`a1` = Lane1 的普通 ALU 执行缓冲。
- `ALU0` 执行 `a0`，`ALU1` 执行 `a1`。
- load/store **不进入 a0/a1**，从 IQ 直接送 LSU（见后文）。

---

## 1. 后端在整机里的位置

```text
core_ooo（前端/提交线）                    backend_ooo（执行/存储线）
┌─────────────────────────┐   dispatch[W]   ┌──────────────────────────────┐
│ frontend_ooo (取指/译码) │ ─────────────→ │ skid / tail 两级 dispatch缓冲 │
│ rename (RAT/cRAT/free)   │                │        ↓                      │
│ rob (ROB/commit/recover) │ ←── commit[W] ─│ issue_queue (IQ, IW=2)        │
│                          │                │   ↓ lane0        ↓ lane1      │
│                          │ ←── cdb[R] ───│ a0 (非访存)      a1 (普通ALU)  │
│                          │ ← complete[W] ─│   ↓ ALU0/div      ↓ ALU1       │
│                          │ ← br_update ──│   └──────┬────────┘              │
│                          │ ── squash ───→│        CDB (4源→R=2)            │
└─────────────────────────┘                │   ↑ LSU load/store (单端口)     │
                                           └──────┬───────────────────────────┘
                                                  ↓ data_mem / ld / st
                                           mem_subsystem → axi_mem_if → AXI
```

- **core_ooo** 负责“按程序序确认”：取指、rename、ROB、commit、精确恢复。
- **backend_ooo** 负责“乱序执行到完成”：发射、读 PRF、执行、广播、
  complete、分支结果。
- 两者之间只有 `if_defs.sv` 定义的扁平总线；后端不能跨层次引用前端内部
  信号。

---

## 2. 后端文件清单（今天只需要知道职责）

| 文件 | 今天的理解程度 | 职责 |
| --- | --- | --- |
| `backend_ooo.sv` | **重点读** | 后端顶层：skid/tail、IQ 例化、a0/a1、PRF、ALU、divider、LSU、CDB、complete、br_update、squash、backend_ready |
| `issue_queue.sv` | 只看端口/例化 | 发射队列；Day 2 深入 |
| `prf.sv` | 只看端口/例化 | 物理寄存器堆；Day 2 深入 |
| `cdb.sv` | 只看端口/例化 | CDB 仲裁与 hint；Day 2 深入 |
| `alu.sv` | 只看接口 | 组合 ALU + 乘法器；Day 3 深入 |
| `divider.sv` | 只看接口 | 多周期除法；Day 3 深入 |
| `lsu.sv` | 只看端口/例化 | load/store 执行；Day 4–5 深入 |
| `lsq.sv` | 只看端口/例化 | load/store 排序队列；Day 4–5 深入 |
| `mem_subsystem.sv` | 暂时跳过 | I$/D$/line cache/AXI 仲裁；Day 6 |
| `axi_mem_if.sv` | 暂时跳过 | AXI4-Lite 主机；Day 6 |

辅助阅读：
- `cpu_config.sv`：参数；
- `if_defs.sv`：字段偏移；
- `rv32_defs.sv`：ALU op / 操作数选择；
- `student_top_ooo.sv`：backend 的 feature 参数和 cache 开关。

---

## 3. 接口契约：后端必须遵守什么

先看 `if_defs.sv`。你不需要背偏移，只要知道 bus 里有什么。

### 3.1 `dispatch[W]`（core_ooo → backend）

每个 lane 包含：

```text
valid, pc, inst, imm, rd, reg_we,
alu_op, a_sel, b_sel, wb_sel,
is_branch, is_jal, is_jalr, is_load, is_store,
illegal, mem_size, mem_unsigned,
dest_tag, src1_tag, src1_ready, src2_tag, src2_ready,
lsq_id, rob_idx
```

关键语义：

- `dest_tag` 是**唯一物理寄存器 tag**，即使 `reg_we=0` 也分配；完成/回收
  都靠它。
- `src1_ready/src2_ready` 是 rename 时 RAT/busy 的快照。后端 dispatch 时
  还要用本拍 CDB 做一次旁路，否则 producer 刚在本拍广播、consumer 却
  记着 ready=0，会永远等一个不会再发的 CDB。
- `lsq_id` 是前端 rename 分配的循环 id，LSQ 用它索引表项。
- `rob_idx` 是 ROB 表项序号，用于前端恢复排序；后端用它查 `rob_seq`
  （P1/P2）或直接接收 `squash_sequence`（current）。

### 3.2 `commit[W]`（ROB → backend）

```text
valid, tag, is_store, is_load, lsq_id
```

- load commit：释放 LSQ 表项。
- store commit：把 LSQ 表项标记 committed；之后才允许 drain 写内存。
- backend 不应当把 commit 当成“执行完成”；它只是架构提交。

### 3.3 `cdb[R]`（backend → core_ooo，同时后端内部唤醒）

```text
valid, tag, value, exception
```

- 有值结果（ALU、load、divider）走 CDB；ROB 按 tag 置 done，rename 清
  busy，IQ 清 ready，PRF 写入。
- `exception` 与结果同拍告诉 ROB。
- R=2 时每拍最多两个结果；后端内部还要用 CDB 唤醒 IQ。

### 3.4 `complete[W]`（backend → core_ooo）

```text
valid, tag, exception
```

- 无值完成：store、branch、非写回 ALU、非法指令。
- 与 CDB 二选一；同一条 uop 不能同时发 CDB 和 complete。
- 当前后端 complete FIFO 每拍**只驱动 lane0**（只产生一条），因为：
  - lane1 只允许普通写回 ALU，一定有 CDB 结果；
  - store/branch/非写回/非法都只可能来自 lane0。
- 你的模拟器里 complete 可能只是一个“完成脉冲”；这里它是一条总线，
  ROB 每拍吸收。

### 3.5 `br_update`（backend → core_ooo）

```text
valid, pc, taken, target, is_jalr, tag
```

- 每条解析完成的分支/跳转发一条；ROB 用 `tag` 找到 ROB 表项，和保存的
  预测比较，不一致就 redirect/squash。
- **精确恢复前提**：分支/跳转在 ROB 收到它的 `br_update` 之前不得提交。
  这是前后端协议，不是后端能单方面保证的。
- 当前实现的 `br_update` 是**组合**输出（`br_issue`），不是 `br_valid_q`
  寄存后再发；`br_valid_q` 是历史/调试遗留，不要被它误导。Day 3 细讲。

### 3.6 `squash`（core_ooo → backend）

```text
valid, rob_idx
```

- 丢弃比该 rob_idx 更年轻的所有在飞 uop（按 dispatch 顺序）。
- 后端用 `squash_sequence`（32-bit dispatch seq）做比较，而不是直接用
  循环 rob_idx 的半窗口。
- 当前 top 打开 `EXTERNAL_SQUASH_SEQUENCE=1`：`squash_sequence` 由
  `core_ooo` 在 ROB 产生 squash 的同拍寄存分支的 age，后端直接使用；
  避免在关键路径上做 `rob_seq[rob_idx]` 查表。
- squash 不只清 IQ：a0/a1、ALU/div 结果缓冲、complete FIFO、LSU/LSQ
  的年轻项都要处理。

### 3.7 `backend_ready`（backend → core_ooo）

- 当前实现：`backend_ready = !tail_valid`。
- 它不是“IQ 有空位”，也不是“LSU 不忙”；它是后端 dispatch 缓冲还有
  没有第二组空间。
- 反压语义：`backend_ready=0` 时前端冻结 lane、IF/ID、取指，保持到恢复。

---

## 4. `backend_ooo.sv` 顶层逐块

建议打开 `verilog/backend_ooo.sv`，按下面顺序看；不要从第一个
`always_comb` 顺着读。

### 4.1 参数和特征开关

`backend_ooo` 的 parameter：

```systemverilog
W = CPU_ISSUE_WIDTH,
STORE_DATA_CAPTURE,
ORDERED_STORE_COMMIT,
DISPATCH_ALU_BYPASS,
RAW_MEMORY_HINT,
EXTERNAL_SQUASH_SEQUENCE,
EXECUTION_LOOKAHEAD,
MEMORY_BASE_LOOKAHEAD,
DISPATCH_CONTROL_BYPASS
```

`student_top_ooo.sv` 里当前全部打开（高性能 profile）：

```systemverilog
backend_ooo #(
  .EXTERNAL_SQUASH_SEQUENCE(1),
  .RAW_MEMORY_HINT(1),
  .EXECUTION_LOOKAHEAD(1),
  .MEMORY_BASE_LOOKAHEAD(1),
  .STORE_DATA_CAPTURE(1),
  .ORDERED_STORE_COMMIT(1),
  .DISPATCH_ALU_BYPASS(1),
  .DISPATCH_CONTROL_BYPASS(1)
) u_backend (...);
```

今天只需要知道它们大致属于哪类：

| 参数 | 解决什么 | 细节 |
| --- | --- | --- |
| `EXTERNAL_SQUASH_SEQUENCE` | 避免 backend 用 rob_idx 查 age | Day 1 下文 |
| `RAW_MEMORY_HINT` | 更早判断 compute 结果一定能写回 | Day 2 |
| `EXECUTION_LOOKAHEAD` | 让 a1 消费者在结果写回同拍被选中 | Day 2/3 |
| `MEMORY_BASE_LOOKAHEAD` | 让 load/store 地址基址用同拍写回值 | Day 2/4 |
| `STORE_DATA_CAPTURE` | store 先发地址，数据稍后从 CDB 捕获 | Day 5 |
| `ORDERED_STORE_COMMIT` | store 按提交顺序 drain | Day 5 |
| `DISPATCH_ALU_BYPASS` | ready ALU 从 dispatch skid 直接进 a1 | Day 2 |
| `DISPATCH_CONTROL_BYPASS` | ready control 直接进 a0 | Day 2 |

**原则**：这些开关都不改变架构语义；它们只是让某些“已经保证会写回”
的结果更早被使用。正确性仍由 CDB/ROB/rename 的真实状态保证。

### 4.2 dispatch skid / tail：两级弹性缓冲

信号：

```text
skid_valid, skid_vmask, skid_uop, skid_is_load/store, skid_lsq, skid_rob
tail_valid, tail_vmask, tail_uop
skid_drain, skid_push
backend_ready
```

作用：

1. **打断组合环**：`backend_ready → ren_ready → dispatch.valid →
   iq/lsu ready → backend_ready` 会形成组合环。skid 把 dispatch 先收进来，
   ready 只看缓冲占用，不穿过 IQ/LSU。
2. **吸收反压**：IQ 满/LSU 分配冲突时，skid 持有整组 dispatch，前端不用
   重新发。
3. **tail 第二级**：skid 在排空的同时可以接收新的一组；如果下游连续停顿，
   第二组进 tail。`backend_ready=!tail_valid` 意味着“tail 也占了就反压”。
4. **skid 期间更新 ready**：producer 可能在 skid 持有期间通过 CDB 完成，
   `skid_uop_next` 会用本拍 CDB 的 tag 更新保存的 `src1_ready/src2_ready`，
   否则 IQ 会等一个已经过去的广播。
5. **squash 清 skid/tail**：被解析的 branch 已经离开 skid，skid/tail 里的
   内容必然更年轻，整组丢弃。

`skid_drain = skid_valid && iq_in_ready && lsu_alloc_ready && !sq_valid`：
IQ 和 LSU 都能接收、且当前没有 squash 时才排空。
`backend_ready` 只由 tail 决定，不再组合依赖 IQ/LSU ready。

### 4.3 dispatch sequence：32-bit `seq`

P1 用 `rob_seq[rob_idx]` 把 squash 的 rob_idx 映射成 dispatch 序号。
current 仍然保留这个表（`rob_seq`），但 top 打开
`EXTERNAL_SQUASH_SEQUENCE=1` 后 `squash_seq = squash_sequence`，由
`core_ooo` 提供：

- 后端每个被接收的 uop 都有一个 32-bit `seq`，IQ/LSU/LSQ 用它判断
  “是否比 squash 点更年轻”；
- 为什么不用 rob_idx？ROB 是循环窗口，32 项的 rob_idx 在回绕边界上
  不能直接比大小；32-bit seq 单调递增，语义简单。
- `disp_seq` 每接收一组递增；`seq_pending` 把“上一拍接收了几条”延后
  结算，避免 32-bit 加法/比较进入 dispatch ready 关键路径。
- `br_update_sequence = a0_seq_q`：分支执行时把它自己的 seq 送给
  `core_ooo`，与 ROB squash 所有权同拍寄存。

今天只需要知道：**seq 是后端所有 squash 比较的统一货币**。

### 4.4 IQ 例化（细节留到 Day 2）

```systemverilog
issue_queue #(
  .W(W), .IW(2),
  .LANE1_ALU_ONLY(1),
  .LANE1_LOOKAHEAD(1),
  .LANE0_CONTROL_LOOKAHEAD(1),
  .LANE0_SPECIAL_PRIORITY(1),
  .LANE0_ALU_LOOKAHEAD(1),
  .REUSE_ISSUED_SLOTS(0),
  .LANE0_MEMORY_LOOKAHEAD(MEMORY_BASE_LOOKAHEAD),
  .RETIRE_STORE_PREFILL(STORE_DATA_CAPTURE)
) u_iq (...);
```

今天只记：

- IQ 每拍选最多 2 条；
- lane0 可 mem/div/branch/ALU；
- lane1 只普通写回 ALU；
- `memory_uop/memory_seq/memory_addr_only` 是给 LSU 的专用 payload，
  不经过 a0/a1；
- `out_ready[0]/out_ready[1]` 分别握手。

### 4.5 a0 / a1：执行缓冲

这是当前后端和 P1 最大的结构差异之一，也是最容易误解的地方。

```text
IQ selected lane0 (非访存) ──→ a0_uop_q ──→ 下一拍 PRF 读 + ALU0/div/branch
IQ selected lane1 (普通ALU) ─→ a1_uop_q ──→ 下一拍 PRF 读 + ALU1
IQ selected mem (只 lane0)  ──→ LSU（不经过 a0/a1）
```

为什么要有 a0/a1？

- 如果 IQ 选择 → PRF 读 → ALU → 结果缓冲全在一拍组合完成，路径太长
  （ROB/backend 之外的关键路径）。a0/a1 把“选择+读 PRF+ALU”切成两拍：
  - 第一拍：IQ 选中并写入 a0/a1；
  - 第二拍：从 a0/a1 读 PRF、算 ALU。
- 代价是增加一拍执行延迟，但换频率；当前 510 MHz 目标下值得。
- a0/a1 都有 `accept/issue/discard`：
  - `a0_accept`：缓冲能接收新 uop（空、可丢弃、或当前 uop 本拍可发射）；
  - `a0_issue`：缓冲里的 uop 本拍真正执行；
  - `a0_discard`：squash 命中年轻 uop 时丢弃；
  - `a1` 同理。
- a0 支持 ALU/div/branch；a1 只支持普通写回 ALU。load/store 不进缓冲，
  避免旧实验的 load/store 所有权死锁，也保持 LSU 单端口。

### 4.6 PRF：6 个读口 / 2 个写口

当前例化：

```systemverilog
prf #(.W(3), .R(R), .PREDECODED_READS(6'b111100)) u_prf (...);
```

- 6 个读口：
  - 0/1：memory 直连（给 LSU 的 src1/src2，二进制 tag）；
  - 2/3：a1 缓冲（预译码）；
  - 4/5：a0 缓冲（预译码）。
- 2 个写口（R=2）来自 CDB；同拍写，下一拍读。
- `PREDECODED_READS`：在 a0/a1 入队时把 tag 译成 one-hot `rselect`，
  读口只做 OR 归约，缩短 PRF 读 + ALU 的组合路径。最新版还按 bank 分组
  归约（`prf_read_bank`），Day 2 细节。
- memory 口保持二进制 tag，因为它们不经过 a0/a1，用直接 `raddr` 更省。

### 4.7 ALU0/ALU1、divider、分支解析

- `u_alu`：执行 a0 的 ALU 指令，`ENABLE_DIV=0`（除法不在 ALU 里）。
- `u_alu1`：执行 a1 的普通 ALU。
- `u_div`：多周期除法，只由 a0 的 DIV/REM 启动。
- 分支解析在 a0 的 ALU 路径上组合计算 `br_taken/br_target`：
  - JAL：`pc+imm`；
  - JALR：`(src1+imm)&~1`；
  - 条件分支：按 funct3 比较 src1/src2。
- 结果缓冲：
  - `alu_valid_q` / `alu1_valid_q` / `div_valid_q`：CDB 源；
  - `br_valid_q`：历史寄存副本；正式 `br_update` 用组合 `br_issue`；
  - P1 的 `be_complete_valid_q`：非法/非写回非访存的 complete；current
    已经把它改成在 issue 当拍直接压入 complete FIFO（`noval_issue`/
    `control_noval`），代码里不再有单独的 `be_complete_valid_q` 结果缓冲。

### 4.8 LSU 接口：为什么 memory 不走 a0/a1

```systemverilog
.issue_valid (iq_out_valid[0] && issue_ready[0] && i_is_mem),
.issue_uop   (memory_issue_uop),
.issue_seq   (memory_issue_seq),
.issue_src1  (issue_src1),
.issue_src2  (issue_src2),
.issue_addr_only (memory_issue_addr_only),
```

- load/store 只从 lane0 的 IQ 直接进 LSU；它们不占 a0/a1，因为：
  - LSU 只有一个执行端口，放进 a0 会引入额外的所有权/死锁问题；
  - memory 的地址/数据选择是长路径，但由 `memory_issue_uop` 专用旁路
    提供，避免 IQ 选择后的迟到 valid 进入 LSU 输入。
- `issue_src1` 对 memory 有 `MEMORY_BASE_LOOKAHEAD` 的早值旁路：如果
  address 基址正好是本拍写回的结果，LSU 直接用 CDB 值，不必等下一拍。
- `issue_addr_only` 是 store 地址预填：数据源还没 ready 时先把地址写进
  LSQ；store 本体留在 IQ 等数据（`RETIRE_STORE_PREFILL` 时由 LSQ 后续
  从 CDB 捕获数据）。Day 5 细讲。

### 4.9 CDB：4 个源、2 条 lane

```text
源 0: alu0_valid_q   (ALU0)
源 1: alu1_valid_q   (ALU1)
源 2: lsu_load_valid (load)
源 3: div_valid_q    (divider)
```

- `cdb #(.W(2), .R(R), .PRIORITY_ALU0(1), .HINT_OPTIONAL_SOURCE(2))`
- `PRIORITY_ALU0=1`：R>=2 时固定把 lane0 给 ALU0；其余源按轮转。
- `cdb_src_ready[0/1/2/3]` 表示该源本拍被 CDB 吸收；没被吸收的源必须
  保持 valid/value 到下一拍。
- `cdb_wake_valid/tag` 是后端内部 IQ 唤醒用的 CDB 副本。

**hint 是什么？**

当前后端有一堆 `*_hint`/`*lookahead*`：

```text
cdb_hint_ready, raw_memory_hint_mask, memory_hint_mask,
execute_hint_valid/execute1_hint_valid,
iq_lookahead_valid/tag, iq_aux_lookahead_valid/tag,
dispatch_sources_ready
```

它们不是“预测”，而是**基于已寄存的 compute 结果状态**推导出的
“这个结果一定会在本拍写 PRF/这条消费者可以提前进缓冲”的保证。例如：

- `EXECUTION_LOOKAHEAD`：ALU0 当前缓冲里的结果本拍一定写 CDB，因此
  IQ 可以提前选一个只等这个 tag 的 lane1 消费者，先放进 a1；a1 下一拍
  才读 PRF，所以数据已就绪。
- `MEMORY_BASE_LOOKAHEAD`：load/store 的地址基址如果是本拍写回的结果，
  LSU 可以直接用该值。
- `DISPATCH_ALU_BYPASS`：skid 里 ready 的普通 ALU 不经过 IQ，直接进 a1。
- `DISPATCH_CONTROL_BYPASS`：skid 里 ready 的 control 直接进 a0。

正确性边界：

- hint 只影响“提早早一点调度/选择”，**真实写回仍由 CDB 的 src_ready
  和 PRF/ROB 状态决定**；
- 代码里有 `ifndef SYNTHESIS` 断言：如果 hint 声称会写回但实际 CDB 没
  授予，会 `$fatal`；
- 读代码时不要试图第一天完全搞懂所有 hint；先记住“它们是频率/IPC 优化，
  正确性靠断言和真实 CDB”。

### 4.10 complete FIFO

- 无值完成来源：
  - store（issue 时；不代表写内存完成）；
  - branch/jal/jalr（非写回，完成 ROB 表项）；
  - 非写回普通 ALU；
  - 非法指令。
- `noval_issue`：lane0 本拍 issue 且满足无值条件；
- `control_noval`：control bypass 直接进 a0 时的无值完成；
- `cf_push = noval_issue || control_noval`；
- `cf_pop = cf_count != 0`：每拍弹一条 complete；
- squash 时按 `cf_seq > squash_seq` 标记 discard，输出的 complete 被
  压低有效；
- 为什么 P1 没有 FIFO？P1 单发射，store complete 和非写回 ALU complete
  不会同拍；P2/current 双发射 + bypass 后需要 FIFO 来避免多个来源互相
  覆盖，并支持 squash/反压解耦。
- 当前 complete 只驱动 lane0；ROB 的 `complete[W]` 其余 lane 填 0。

### 4.11 br_update 和 squash

- `br_issue = alu_issue && a0_is_branch_any && !(sq_valid && a0_seq > squash_seq)`
- `br_update` 直接用 `a0_pc/br_taken/br_target/a0_dest` 组合输出；
  不经过 `br_valid_q` 的寄存（`br_valid_q` 是历史副本/调试）。
- ROB 在**同一拍**看到 `br_update`，组合比较预测；下一拍产生
  `redirect_valid/squash_valid`。
- backend 收到 `squash` 后：
  - IQ：清 `seq > squash_seq` 的表项；
  - LSU/LSQ：清年轻 load/store；已发出的 load 响应静默丢弃；已提交
    store 不会被清；
  - a0/a1：`a0_discard/a1_discard`；
  - ALU/ALU1/div 结果：按 `seq` 清；
  - complete FIFO：`cf_discard`；
  - divider 在算的年轻 uop：`div_discard`，等 done 后丢弃结果。
- 你模拟器里可能用 rob_idx 判断年轻；这里统一用 `seq`，因为 ROB 是
  循环窗口，rob_idx 不能直接比大小。

### 4.12 backend_ready / backpressure

```systemverilog
skid_drain    = skid_valid && iq_in_ready && lsu_alloc_ready && !sq_valid;
backend_ready = !tail_valid;
skid_push     = (|disp_valid) && backend_ready;
```

- `backend_ready=1` 时，前端 dispatch 的一组可以整体被 skid 接收；
- skid 可以同拍排空并接收新组；
- 如果 skid 还没排空又来一组，第二组进 tail；tail 占了就
  `backend_ready=0`；
- 这样后端 ready 不再组合依赖 IQ/LSU 内部状态，打破长组合环，也给
  dispatch 两级弹性。

---

## 5. 正确性 vs 性能：一张表

| 机制 | 类别 | 不改变什么 | 如果去掉 |
| --- | --- | --- | --- |
| skid/tail | 频率/反压 | dispatch 语义 | 组合环、前端频繁停顿 |
| a0/a1 | 频率 | 执行结果 | IQ→PRF→ALU 路径变长 |
| 双 CDB | IPC | 结果总数 | 结果缓冲更容易满，写回变慢 |
| lane1 只 ALU | 简化 | 架构语义 | 需要第二 LSU/div/branch 端口和 complete 仲裁 |
| complete FIFO | 正确性/解耦 | 无值完成语义 | 同拍/连续完成可能丢 |
| hint/lookahead | 时序/IPC | 真实 CDB/PRF 状态 | 性能下降，功能不变（断言保护） |
| external squash seq | 时序 | squash 语义 | 关键路径多一级查表 |
| 预译码 PRF | 时序 | 读数据 | PRF 读 + ALU 路径变长 |
| store prefill/capture | IPC | 访存顺序 | store 地址未知阻塞 load |
| line cache/D$ | IPC | 内存一致性 | 每次访问都走 10 拍 AXI |

---

## 6. 今天建议的阅读顺序（约 3–4 小时）

1. `cpu_config.sv` + `if_defs.sv`（30 min）
   - 记住 W/IW/R/ROB/PRF/IQ/LSQ 默认值；
   - 只记 dispatch/cdb/complete/commit/br_update/squash 字段，不背偏移。
2. `backend_ooo.sv` 端口 + 例化部分（45 min）
   - 找到 skid/tail、IQ、a0/a1、PRF、ALU、LSU、CDB、CF 的例化；
   - 画出 block diagram（可以照抄第 1 节再补信号）。
3. `backend_ooo.sv` 的 issue 路由 + 结果缓冲 + complete + br_update +
   backend_ready（60 min）
   - 只追一条 ALU 和一条 store 的路径；
   - 不展开 hint 的具体布尔式。
4. `prf.sv` / `cdb.sv` 接口（30 min）
   - 知道 6 读口/2 写口、4 源/2 lane、hint 端口存在即可。
5. `student_top_ooo.sv` backend 例化（20 min）
   - 确认所有 feature 打开，cache 开关在 top。
6. 写自测问答（30 min）。

---

## 7. 自测问题（先自己答，再看代码）

1. 当前 `W`、`IW`、`R` 分别是多少？它们各控制什么？
2. 为什么 `backend_ready` 只等于 `!tail_valid`，而不是 `iq_in_ready`？
3. skid 和 tail 各解决什么问题？为什么 squash 要清 skid/tail？
4. `a0`/`a1` 是 PRF 吗？为什么 load/store 不从 a0/a1 走？
5. `a0_accept` 和 `a0_issue` 的区别？什么情况下同拍？
6. 为什么 lane1 只允许普通写回 ALU？这简化了 complete/br_update/CDB 的
   哪些资源？
7. 4 个 CDB 源分别是谁？2 条 CDB 怎么分配？`PRIORITY_ALU0` 为什么？
8. `complete` 和 `CDB` 的分工？store 的 complete 代表写内存完成吗？
9. 为什么 P1 不需要 complete FIFO，而 current 需要？
10. `br_update` 是组合还是寄存？ROB 收到后下一拍发生什么？
11. squash 来了以后，a0/a1、ALU 结果、divider、complete FIFO、IQ、LSU
    分别做什么？
12. `squash_sequence` 从哪里来？为什么不用 `rob_seq[rob_idx]`？
13. `hint_ready_mask` 和 `cdb_src_ready` 的区别？hint 错了功能会错吗？
14. 预译码 PRF 读口解决什么？为什么 memory 口不用预译码？
15. `mem_subsystem` 和 `line cache` 今天可以先不看，但你知道它们接在
    后端的哪个端口吗？

---

## 8. Day 1 完成标准

- 你能在白纸上画出：core_ooo → dispatch → skid/tail → IQ → a0/a1/LSU →
  ALU/div/load → CDB/complete → ROB。
- 你能用 2 分钟解释“为什么有双发射、双 CDB、a0/a1、complete FIFO、
  external squash seq”。
- 你能指出当前代码里哪些是正确性机制，哪些是 hint/性能旁路。
- 你把不懂的点列成清单（例如 hint 的具体布尔式、IQ 年龄矩阵、LSQ 快照），
  留到 Day 2–6。

---

## 9. Day 2 预告

Day 2 会深入：

- `issue_queue` 的年龄矩阵/双 lane 选择/lane1 限制/地址预填/lookahead；
- `prf` 的 6 读口、预译码、banked read；
- `cdb` 的 4 源 2 lane 仲裁、`PRIORITY_ALU0`、`hint_ready_mask` 和
  `cdb_compute_hint` 的“保证写回”语义。

先把 Day 1 的 block diagram 和 15 个自测问题过一遍，再开始 Day 2。

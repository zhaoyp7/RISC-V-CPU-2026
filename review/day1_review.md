# Day 1：从你的 Tomasulo 模拟器，到现在的 RTL 后端

> 我看过你给的仓库：`serene-analysis/RISCV_CPU-simulator`。
> 它不是“随便写写的函数调用”，而是已经做了周期级建模：
>
> - `src/utils.h` 里每个状态都是 `Unit<T>{curr, next}`；
> - `src/simulator.cpp` 每轮先随机打乱 `move()` 顺序、再随机打乱 `tick()`
>   顺序，用来验证“模块执行顺序不影响结果”；
> - 有 `IF_IS`、`ArithRS`、`BranchRS`、`ALU`、`BU`、`CDB`、`ROB`、`LSQ`、
>   `DMEM`、`RAT`、`RegFile`；
> - 分支预测是 256 项 2-bit BHT；
> - 数据内存有 8 个 entry、3 轮延迟，I/D 分开；
> - CDB 每拍在 ALU/BU/LS 之间轮转，只有一个结果；
> - RAT 里存的是 **ROB tag**，提交时 `ROB::move` 真正写 `RegFile`。
>
> 所以之前那份 Day 1 说“你的模拟器没有时钟边界”是不对的。你的模拟器
> 已经模拟了硬件时序；RTL 不是“突然有时钟了”，而是把同样的时序模型
> 落成更宽的硬件：双发射、多个 CDB、PRF、Cache、AXI、频率流水线。
>
> 今天只讲清楚两件事：
>
> 1. **你的模拟器里没有显式 PRF，RTL 里有；这到底是什么，为什么两种写法
>    都成立。**
> 2. **从你的单发射 Tomasulo，到当前后端，究竟加了哪些结构，各自是被
>    什么问题逼出来的。**
>
> 今天不要求读任何一行 Verilog。代码从 Day 2 开始看。

---

## 1. 先把你现在的模拟器说准确

你的模拟器可以画成：

```text
IF_IS（PC + I-MEM + BHT + 顺序分配 ROB）
   │
   ├── ArithRS ──→ ALU ──┐
   ├── BranchRS ─→ BU  ──┼──→ CDB（每拍一个赢家）──→ ROB / RS 唤醒
   └── LSQ ──────→ DMEM ┘
                              │
                              └──→ ROB 提交时写 RegFile
```

几个关键点，和 RTL 对得上：

- **单发射**：每拍 ALU 选一条、BU 选一条、DMEM 选一条，但 CDB 只有一个，
  所以整体最多一个结果写回，IPC 上限 1。
- **RS 是“等 tag”的**：`ArithRS`/`BranchRS` 里 `qj/qk` 是 ROB tag；
  CDB 广播 `(rob_tag, result)`，RS 把值抓进 `vj/vk`。
- **ROB 是唯一 ID 来源**：`ROB::allocate` 给每条指令一个递增的 `rob_tag`；
  RAT 把架构寄存器映射到这个 `rob_tag`。
- **值在哪里？** 执行结果先写进 ROB entry 的 `value`；提交时
  `ROB::move` 调 `Regfile.write(rd, value)`，才真正写 32 项架构寄存器。
- **没有 PRF**：`RegFile` 就是 32 个架构寄存器，只在提交时写。
- **内存不是完全串行**：DMEM 有 8 个 entry，load/store 可以在里面排队、
  3 轮后返回；I-MEM 和 D-MEM 分开。
- **分支在提交时更新 BHT**：`ROB::move` 在提交分支时调用
  `IF_IS::update_bht`；不是取指时更新。
- **已经有时序隔离**：`move()` 只算 next，`tick()` 才提交 curr；模块顺序
  随机，说明你已经理解“硬件元件并行、顺序无关”。

所以你的模拟器不是“没有硬件的五级流水”，而是一个**周期级、单发射、
ROB-tag 作为版本号的 Tomasulo 模型**。当前 RTL 是同一个 Tomasulo 思想在
更宽、更快、带存储层次的方向上实现。

---

## 2. 你没有写 PRF：那是什么，为什么 RTL 里有

这是你这次最需要先搞懂的概念。先给结论：

> **PRF（Physical Register File，物理寄存器堆）是“存放所有投机结果”的
> 寄存器数组。你的模拟器没有单独的这一块，而是把投机结果放在 ROB entry
> 里，提交时再写 32 项架构 RegFile。两种都是 Tomasulo 的正确实现，只是
> 结果存放位置不同。**

### 2.1 为什么需要“版本”

看两条指令：

```asm
add x1, x2, x3     # 产生一个新的 x1 版本
add x4, x1, x5     # 要用上面那个新的 x1
```

如果只有 32 个架构寄存器，第一条还没提交、第二条就要读 x1，怎么办？
Tomasulo 的做法是：给第一条的 x1 一个**新的内部编号**，第二条的源操作数
记这个编号，等第一条算出结果后按编号唤醒。

这个“内部编号”在你的模拟器里是 **ROB tag**；在 RTL 里是 **PRF 的物理
寄存器号**。

### 2.2 你的模拟器：ROB tag 就是版本号，ROB entry 就是结果存放处

你的代码流程是：

```text
ROB::allocate(...) → 返回 rob_tag
RAT::mark(rd, rob_tag) → RAT[rd] 记住这个 tag
ArithRS 的 qj/qk = RAT 查出的 rob_tag
ALU 算出结果 → CDB 广播 (rob_tag, result)
RS 收到 CDB → 把 result 填进 vj/vk，qj/qk 清 0
ROB entry 记下 value、done=1
ROB 提交时 → Regfile.write(rd, value)
```

关键点：

- 没有单独的“物理寄存器数组”。
- 每个 ROB entry 里存一个 32-bit `value`；RS 里也暂存 `vj/vk`。
- 32 项 `RegFile` 只在提交时写，所以它永远是**架构状态**，不含投机值。
- `rob_tag` 既是“哪条指令”，也是“哪个结果版本”。ROB 槽位被提交释放后，
  这个 tag 才可能被重用。

这是完全正确的 Tomasulo；很多教学模拟器都这么做，因为它省掉了“物理
寄存器分配/释放”的代码。

### 2.3 RTL：PRF 是结果存放处，ROB 只存控制信息

当前 RTL 换了另一种实现：

```text
rename（RAT + free list + busy）分配一个物理寄存器号 dest_tag
RAT[rd] = dest_tag
RS（issue_queue）的 src1_tag/src2_tag 是物理寄存器号
CDB 广播 (dest_tag, value)
PRF 在同一拍把 value 写进 dest_tag
消费者下一拍按 dest_tag 读 PRF
ROB 只记 dest_tag、old_tag、PC、控制位、done 等，不存 32-bit value
commit 时更新 cRAT（rd -> dest_tag），并释放 old_tag 回 free list
```

`verilog/prf.sv` 就是那个“物理寄存器数组”：

- 大小是 `CPU_PRF_SIZE`（默认 48，高性能 profile 64），不是 32；
- 每个 entry 32-bit；
- 有多个读口/写口（当前 6 读、2 写），因为双发射/多个执行缓冲要同时读；
- 提交时**不写 PRF**，只更新映射；值在 CDB 写回时已经写过了。

你的模拟器里没有这个东西，是因为你用 ROB entry 的 `value` 代替了它；
你的 `RegFile` 是 32 项架构寄存器，对应的是 RTL 里“提交后的架构状态”，
而不是 `prf.sv`。

### 2.4 两种实现的 tag 名字要分清

这是读 RTL 最容易犯的错：

| 概念 | 你的模拟器 | 当前 RTL |
| --- | --- | --- |
| 指令的唯一 ID | `rob_tag` | `rob_idx`（ROB 槽位） |
| 结果版本/寄存器编号 | 也是 `rob_tag` | `dest_tag`（PRF 物理号） |
| RAT 里存什么 | `rob_tag` | `dest_tag` |
| CDB 广播的 tag | `rob_tag` | `dest_tag` |
| source 的 tag | `qj/qk` = `rob_tag` | `src1_tag/src2_tag` = `dest_tag` |
| 投机结果存哪 | ROB entry 的 `value` | PRF |
| 提交时写什么 | `RegFile[rd] = value` | 只更新 cRAT，释放 old_tag |
| x0 | `RegFile[0]` 恒 0 | `PRF[0]` 恒 0，且不分配 |

举例，同样一条 `add x1, x2, x3`：

- 你的模拟器：ROB 分配 `rob_tag=10`；RAT[x1]=10；CDB 广播 `(10, value)`；
  ROB 存 value；提交时 `RegFile[x1]=value`。
- RTL：rename 从 free list 拿 `dest_tag=5`；RAT[x1]=5；CDB 广播 `(5, value)`；
  PRF[5]=value；ROB 记 `dest_tag=5`、`old_tag`；提交时 cRAT[x1]=5，
  把 old_tag 放回 free list。

**所以：`dest_tag` 不是 ROB tag，也不是架构寄存器号；它是 PRF 的下标。**
读 RTL 时看到 `src1_tag/ dest_tag / cdb_tag` 都指这个；`rob_idx` 才是
ROB 槽位。`lsq_id` 又是另一个命名空间。

### 2.5 为什么 RTL 要选 PRF，而不是照抄你的 ROB-value 模型？

两种都能工作，取舍不同：

- **ROB-value 模型（你的模拟器）**
  - 优点：不需要 free list，不需要单独的物理寄存器数组；RAT 直接存 ROB tag；
    ROB entry 本身就是结果存储。
  - 代价：每个 ROB entry 要存 32-bit value；结果写回和提交都在 ROB 上；
    物理寄存器数量被 ROB 深度限制；读源值要走“ROB/RS 里的值”，
    多读口扩展不自然。
- **PRF 模型（RTL）**
  - 优点：结果值和 ROB 控制信息解耦；PRF 可以比 ROB 大（48/64 vs 16/32），
    支持更多在飞版本；多读口/多写口是标准寄存器堆；提交只改映射，
    不需要 32-bit 写口。
  - 代价：需要 free list、busy 位、cRAT、old_tag 回收，rename/恢复复杂；
    PRF 读口多，面积大。

课程 RTL 选 PRF，是因为要双发射、多个执行缓冲、6 个读口、2 个写口，
并且要在 500MHz 下做时序优化；PRF 更容易扩展这些端口。你的模拟器选
ROB-value，是因为它更简单，功能完全正确。

**Code Review 如果问“为什么需要 PRF”，可以这样答：**
> 它是 Tomasulo 寄存器重命名的一种实现。我们把架构寄存器映射到物理
> 寄存器，投机结果写 PRF，提交只更新 cRAT 并释放旧物理寄存器。
> 模拟器里用 ROB tag 和 ROB entry 的 value 代替 PRF 也能正确工作，
> 只是把结果存储放在 ROB 里；两种是不同取舍。

### 2.6 PRF 不是什么

- 不是 32 项架构寄存器（那是 `RegFile` 的概念；RTL 里 `regfile.sv` 只给
  顺序基线用）。
- 不是 Cache。
- 不是 ROB；ROB 存的是“指令状态/顺序”，PRF 存的是“值”。
- 不是“每条指令都要写”：`reg_we=0` 的 uop 也会分配 `dest_tag`，但只是
  为了完成/回收标识；它不会产生 CDB 值、不写 PRF，而是走 `complete`。

---

## 3. 当前版本的数字和“104 分”从哪来

| 版本 | 形态 | IPC | 面积 | 频率 |
| --- | --- | ---: | ---: | ---: |
| P1（`0d6e07f`） | 单发射，1 ALU / 1 LSU / 1 CDB，无 D$ | 0.1689 | 17.2k µm² | 64 MHz |
| P2（`a95a938`） | 双发射，双 I$ bank，2 CDB，流水化访存 | 0.5507 | 24.3k µm² | 56 MHz |
| 当前 main（`a8dc191`） | 双发射 + D$/line cache + 频率优化 | 1.105 | 32.6k µm² | 510 MHz |

当前高性能 profile 满足课程第三档（IPC > 1.0985、面积 < 36k、频率 ≥ 300MHz），
再加 500MHz 档的加分，约 **104 分**。

注意：这是**高性能 profile**：ROB32/PRF64/IQ8/LSQ16/CDB2，并打开小读
cache 和 16KiB line cache。仓库默认配置是 ROB16/PRF48、cache 关闭，
跑不出这组数字；final CR 如果要现场演示，先确认用哪套配置。

为什么不能停在 P1：

- P1 是单发射、1 CDB、无 D$，每次 load/store 都走 10 拍 AXI；
- P1 前端 slot 是“填满再取走”，W=1 时一条指令至少 2 拍；
- 分支预测在 I$ 响应侧，taken 会多一个气泡；
- load 一次只有一个。

P1 的 0.17 IPC 不是 Tomasulo 算法的问题，而是这些硬件实现选择的问题。

---

## 4. P1：最接近你模拟器的 RTL，但寄存器实现已经不同

P1 的模块对应关系：

| 你的模拟器 | P1/当前 RTL |
| --- | --- |
| `IF_IS` + PC + BHT | `frontend_ooo.sv`、`icache_pipe.sv`、`bpu.sv`、`pc_unit.sv` |
| `decoder` | `decoder.sv` |
| `RAT` | `rename.sv`（但存 PRF 物理号，不是 rob_tag） |
| `ROB` + 提交 | `rob.sv`、`commit.sv` |
| `ArithRS` + `BranchRS` | `issue_queue.sv`（合并成一个 IQ） |
| `RegFile` | **`prf.sv`（物理寄存器堆）+ `rename.sv` 的 cRAT** |
| `CDB` | `cdb.sv` |
| `ALU` / `BU` | `alu.sv` + `backend_ooo.sv` 里的分支比较（没有独立 BU） |
| `LSQ` + `DMEM` | `lsu.sv` + `lsq.sv` + `mem_subsystem.sv` + `axi_mem_if.sv` |
| Top | `core_ooo.sv`、`backend_ooo.sv`、`student_top_ooo.sv` |

两个容易误解的点：

1. **P1 已经是 PRF + cRAT 模型**，不是你的 ROB-value 模型。它的 `rob_idx`
   和 `dest_tag` 是分开的。
2. **P1 的内存并发比你模拟器还差**：你的 DMEM 有 8 个 entry、3 轮延迟；
   P1 为了接课程 AXI，一次只允许一个 load、每次约 10 拍。P1 的低 IPC
   有一部分是“内存实现退化”，不是 OoO 本身变差。

P1 仍然值得先读，因为它是单发射、1 CDB、结构最接近你脑子里的 Tomasulo；
只要记住“寄存器存储换了实现，分支没有独立 BU”这两个差异。

---

## 5. 变化一：从“一个单发射数据通路”到“前后端两半 + 队列”

你的模拟器已经是周期级的，但它还是**一个整体**：

```text
IF_IS → RS/ROB/LSQ → ALU/BU/DMEM → CDB → ROB
```

所有模块在同一个 `simulator.cpp` 循环里 tick；某个 buffer 满就用
`ISStall`/`stall`/`nearly_full` 反压。这个模型是对的，但它的“反压”是
模块级布尔，缓冲深度也小。

当前 RTL 把整机拆成两半：

```text
core_ooo（前端/提交）  ── dispatch ──→  backend_ooo（执行/存储）
      ↑                                  │
      └──── commit / squash / br_update ─┘
```

中间用冻结总线连接，后端内部又有很多队列：

- 前端 fetch FIFO、decode FIFO；
- 后端 dispatch 的 skid/tail；
- IQ（保留站）；
- a0/a1 执行缓冲；
- load 结果 FIFO、LSQ、line cache 的队列。

为什么要拆成两半、加这么多队列？

- 双发射后，前端每拍可能产出 2 条，后端不一定每拍都能吸收（IQ 满、
  LSU 冲突、ROB 满）；如果没有 dispatch 缓冲，前端会被后端组合反压，
  关键路径很长。
- 内存/cache 的延迟是变化的（命中 1–2 拍，miss 10+ 拍），不能像固定
  3 轮 DMEM 那样让整条流水线一起等。
- 频率要上 500MHz，不能有一条贯穿前后端的组合路径；队列就是时钟边界。

所以当前代码里的 `skid/tail` 不是“新的流水级”，它就是 **dispatch 的
两级缓冲**：前端送来的一组 uop 先收下，后端能排空就排空，不能就先存着。
你的模拟器里的 `buf`/`stall` 是同一个思想，只是 RTL 做得更深、更宽。

---

## 6. 变化二：单发射 → 双发射

你的模拟器每拍最多一个 CDB 赢家，所以 IPC 上限 1。当前 RTL 每拍最多
选 2 条发射，IPC 上限 2。

为了这个“2”，必须加：

- 前端每拍取 2 条：双 I$ bank；
- rename/ROB/commit 两条 lane；
- IQ 每拍选 2 条 ready；
- 第二个 ALU；
- 第二条 CDB（两个 ALU 结果同拍写回）；
- PRF 第二个写口；
- 唤醒/完成一次处理多个 tag。

但当前实现不是简单复制两份，而是做了一个关键简化：

> **lane 0 可以做任意操作（ALU/load/store/div/branch），
> lane 1 只做普通写回 ALU。**

为什么？后端只有一个 LSU、一个 divider、一个分支解析口。若 lane1 也能
访存/除法/分支，就要第二套 LSU、第二个 `br_update`、第二套 complete，
面积/复杂度会爆炸。把 lane1 限制成普通 ALU，保留了“两条独立 ALU 指令
同拍执行”的主要收益。

这个限制的直接后果：

- 分支只在 lane0 执行；你的模拟器里是独立 `BranchRS` + `BU`，当前没有
  独立 BU，分支比较在 lane0 的 ALU 路径里做。
- `br_update` 只需要一套。
- `complete`（store/branch/非写回等无值完成）只可能来自 lane0，所以
  每拍一条就够。
- lane1 的结果一定走 CDB，不产生 complete。

第二个变化是 **CDB 从一条变成两条**：

- 你的 `CDB::move` 每拍在 ALU/BU/LS 之间轮转选一个，只有一套结果广播。
- 当前后端有 4 个结果源：ALU0、ALU1、load、divider；2 条 CDB。
- 2 个 ALU 可能同拍各出一个结果，单 CDB 会让一个等下一拍；2 条 CDB +
  PRF 2 个写口解决写回带宽。
- 代价是唤醒逻辑：同拍可能有多个 tag 广播，IQ/rename/ROB 都要能处理。

---

## 7. 变化三：内存从“8-entry DMEM/固定 3 轮”变成“AXI + Cache + 多 outstanding”

你的 DMEM 其实不弱：8 个 entry、3 轮延迟、I/D 分开，load/store 可以
在 DMEM 里排队。问题是 RTL 的外部内存是 AXI4-Lite，一次事务约 10 拍，
而且 I$ 回填/D$ miss 都要占用。

当前版本在内存上做了几层：

1. **P1**：一次一个 load，所有访问走单事务 AXI；无 D$。这就是 P1 IPC
   低的主因。
2. **P2**：load 流水化、多笔在途、store-to-load forwarding、流水写。
3. **当前**：
   - LSU 内小读 cache（4 组 × 2 路 × 4B），load 命中不走 AXI；
   - top 里 32B 行、16KiB line cache，利用空间局部性；
   - I$ 双 bank + line 预取；
   - mem_subsystem/axi_mem_if 支持多笔在途读写，owner FIFO 按序路由；
   - store 地址预填、数据晚到捕获、按提交顺序 drain。

为什么 store 不能“执行完就写内存”？

- 你的模拟器也是提交后才真正写 DMEM（LSQ 等 ROB 的 `Rbuf`，然后
  `DMEM_operation`）。
- RTL 同样：store issue 只产生 `complete`，表示“执行完成”；commit 后
  LSQ 才把它排到写端口。
- 分支预测错时，年轻 store 可能已经执行但没提交；如果提前写内存，
  无法回滚。所以必须等 commit。

内存部分 Day 4/5/6 细讲；今天只记住：**你的 DMEM 本来就有多 entry
并发，当前 RTL 是在 AXI 10 拍 + cache 的约束下重新实现并增强它**。

---

## 8. 变化四：为了频率，把长路径切开，加“保证提示”

你的模拟器没有真实门延迟，所以 RS 选一条 → 读 RegFile → ALU → CDB 可以
在同一轮 `move()` 里完成。RTL 在 500MHz 下不能这样：组合路径太长。

当前后端的频率优化主要有：

### 8.1 a0/a1 执行缓冲

```text
第一拍：IQ 选中 → 写入 a0（lane0 非访存）/ a1（lane1 普通 ALU）
第二拍：从 a0/a1 读 PRF → ALU → 结果缓冲
```

a0/a1 不是寄存器堆，是执行前的暂存寄存器。代价是 ALU 指令多一拍延迟，
收益是 IQ 选择 → PRF 读 → ALU 的组合路径被切开，频率能上 500MHz。
load/store 不经过 a0/a1，直接从 IQ 去 LSU。

### 8.2 预译码 PRF

PRF 有很多读口。如果每个读口都做“6-bit tag → 48/64 选 1 的大 mux”，
路径很长。当前在 a0/a1 入队时就把 tag 译成 one-hot，读口只做 OR 归约，
再按 bank 分组。这是纯时序优化，不改变读值。

### 8.3 乘法器

你的模拟器 ALU 是行为级 `a*b` / `/`；RTL P1 也直接写 `a*b` 和组合除法，
综合出来很慢/很大。当前乘法改成 Booth 部分积 + Wallace 压缩 + 分组前缀
进位；除法从 ALU 移到多周期 `divider.sv`，ALU 用 `ENABLE_DIV=0` 不再生成
组合除法。

### 8.4 CDB hint / lookahead

当前后端有一堆 `hint`、`lookahead`。它们不是分支预测，也不是投机执行。
意思是：

> 某个结果已经在结果缓冲里，这一拍**一定**会写 PRF/CDB。
> 提前告诉 IQ/执行缓冲，让消费者早一拍被选中。

例如 `EXECUTION_LOOKAHEAD`：ALU0 缓冲里的结果本拍一定写 CDB，所以 IQ
可以提前选一个只等这个 tag 的 lane1 消费者，先放进 a1；a1 下一拍才读
PRF，数据已经写好了。`MEMORY_BASE_LOOKAHEAD` 类似：load/store 的地址
基址正好是本拍写回的结果时，LSU 直接用该值。

正确性靠什么？

- hint 只影响“提前选择/调度”，真实写回仍由 CDB 的 `src_ready` 决定；
- 代码里有 `ifndef SYNTHESIS` 断言：hint 说会写但实际 CDB 没授予，
  仿真直接 `$fatal`；
- 所以 hint 错了是性能/断言问题，不是架构语义问题。

你的模拟器没有这些，因为它的 RS 选择、读值、CDB 都在同一轮模拟里，
不需要考虑门延迟。

---

## 9. 当前后端文件，用你的话解释

| 文件 | 对应你模拟器的什么 | 现在多了什么 |
| --- | --- | --- |
| `backend_ooo.sv` | 执行/写回顶层 | dispatch skid/tail、a0/a1、complete FIFO、双 CDB 源、squash |
| `issue_queue.sv` | `ArithRS` + `BranchRS` 合并 | 双 lane 选择、年龄矩阵、lane1 只 ALU、load/store 预填、lookahead |
| `prf.sv` | **不是你的 `RegFile`** | 物理寄存器堆 48/64 项、6 读口/2 写口、预译码；你的 `RegFile` 对应 cRAT+提交后的架构状态 |
| `cdb.sv` | `CDB` | 2 条 lane、4 个源、轮转/PRIORITY_ALU0、hint |
| `alu.sv` | `ALU` | Booth 乘法、ENABLE_DIV=0；分支比较在 backend 的 lane0 |
| `divider.sv` | 你模拟器没有独立除法器 | 多周期 FSM、busy/done、squash discard |
| `lsu.sv` | `LSQ` 的访存执行部分 | 多 outstanding load、LSQ 查询、forwarding、读 cache、store 预填 |
| `lsq.sv` | `LSQ` | 快照查询、年龄矩阵、store 数据捕获、ordered drain |
| `mem_subsystem.sv` | `DMEM` | 多客户仲裁、line cache、多 outstanding AXI |
| `axi_mem_if.sv` | 你的 IMEM/DMEM 直接访问 | AXI4-Lite 五通道、读写队列/信用 |

你的模拟器里 `RAT + ROB + RegFile` 三个东西，在 RTL 里变成：

```text
RAT（rename）+ ROB（rob_idx/控制）+ PRF（值）+ cRAT（提交映射）
```

`regfile.sv` 只是旧顺序基线的 32 项架构寄存器，不在 OoO 数据通路里。

---

## 10. 一条 ALU 指令现在怎么走

| 步骤 | 你的模拟器 | 当前 RTL | 为什么变 |
| --- | --- | --- | --- |
| 取指 | `IF_IS` 取一条 | 双 bank I$，每拍 1–2 条，进 fetch FIFO | 双发射带宽/反压 |
| 译码/rename | RAT 查 rob_tag | 两个 decoder + rename 两条 lane，分配 PRF dest_tag | 双发射 + PRF |
| 分派 | 直接进 RS/ROB | dispatch 总线 → skid/tail → IQ/ROB | 前后端时钟边界/反压 |
| 发射 | ArithRS 选一条 | IQ 选最多两条，lane1 只 ALU | 双发射 |
| 读值/执行 | RS 读 RegFile + ALU 同轮 | IQ → a0/a1 暂存 → 下一拍 PRF 读 + ALU | 提频率 |
| 写回 | CDB 广播 rob_tag+value | 2 条 CDB 广播 PRF tag+value，PRF 同拍写 | 两个 ALU 结果 |
| 完成 | CDB 同时让 ROB done | 有值走 CDB；无值（store/branch/非写回）走 complete | 值总线和完成总线分开 |
| 提交 | ROB 写 `RegFile[rd]` | ROB 更新 cRAT/释放 old_tag；值已经在 PRF | PRF 模型 |

**最重要的一行**：你的模拟器提交时写 32 项 `RegFile`；RTL 提交时不写
PRF，只更新 cRAT 和释放 old_tag。值在 CDB 写回时已经进了 PRF。

### load 的简化版

你的 LSQ 把 load 放进 lq，等 base/data ready 后发给 DMEM；DMEM 3 轮后
CDB 返回。当前 LSU：

```text
IQ 发射 load → pending load 槽（按 lsq_id，不是 FIFO）
→ 查 LSQ：更老 store 地址未知/同字未写完？等
→ 查读 cache：命中直接出结果；miss 发 AXI
→ 响应按序进结果 FIFO，可旁路到 CDB
```

多了：多 outstanding、LSQ 快照查询、forwarding、read cache。

### store 的简化版

你的模拟器：store 进 sq，ROB 提交时发 Rbuf，LSQ 再发给 DMEM。
当前 RTL 一样是“commit 后才写”，但多了：

- address-only prefill（地址先填 LSQ，数据晚到）；
- store data 从 CDB 捕获；
- ordered drain（按提交顺序写）；
- 读 cache 失效/写通维护。

### 分支的简化版

你的模拟器：BranchRS 等操作数，BU 算方向和目标，CDB 让 ROB done；ROB
提交时更新 BHT，错误则 flush 并 redirect。
当前 RTL：

- 分支在 lane0 的 ALU 路径算，没有独立 BU；
- 结果产生 `br_update`（tag/pc/taken/target），ROB 用 tag 找表项比较；
- 错误则 redirect 前端 + squash 后端（IQ/LSU/LSQ/a0/a1/结果缓冲）；
- BPU 在取指侧预测（BTB + BHT + 局部历史），比你的 BHT-only 更激进；
- squash 用 32-bit dispatch seq，不是 rob_idx 循环比较。

---

## 11. 今天必须记住的 6 件事

1. **你的模拟器没有 PRF**：RAT 存 rob_tag，投机值在 ROB/RS，提交写 32 项
   RegFile。RTL 有 PRF：RAT 存物理寄存器号，CDB 写 PRF，提交只更新 cRAT。
   两种都正确。
2. **tag 名字分两套**：你的 `rob_tag` 在 RTL 拆成 `dest_tag`（PRF 下标）
   和 `rob_idx`（ROB 槽位）。CDB/complete/src_tag 用 `dest_tag`，ROB 查找
   也用 `dest_tag`；`lsq_id` 又是另一个。
3. **P1 是你的模拟器的单发射近亲**，但已经用 PRF，而且内存并发比你的
   DMEM 还差（一次一个 load、AXI 10 拍）。
4. **双发射不是复制两份**：lane1 只普通 ALU；只有一个 LSU/divider/分支口；
   complete/br_update 只从 lane0 出。
5. **内存多了 Cache/多 outstanding**：你的 DMEM 8 entry/3 轮，RTL 从
   P1 的单事务 AXI 逐步加到 line cache/read cache/多 outstanding。
6. **频率优化把一拍切成两拍**：a0/a1、预译码 PRF、Booth、CDB hint 都是
   为了 510MHz；hint 不是投机，正确性仍由真实 CDB/ROB/rename 保证。

---

## 12. 今天不用深究的东西

- `cdb_hint_ready` / `cdb_compute_hint` 的具体布尔式；
- IQ 年龄矩阵、lane1 lookahead 的每个条件；
- LSQ 的 pairwise age、snapshot、store data capture 细节；
- line cache 的 2 个 MSHR、8 bank、poison fill；
- Booth 乘法器的 17 个 digit/Wallace 压缩；
- ROB 固定槽位/one-hot 完成搜索/恢复 RAT 选择树；
- 具体参数和 104 分 PPA。

今天只要求：能用“PRF 模型/register version、双发射限制、内存层次、
频率 staging”解释为什么当前后端长这样。

---

## 13. 自测问题（概念级）

1. 你的模拟器里 RAT 存的是什么？RTL 里 RAT 存的是什么？为什么可以不同？
2. 什么是 PRF？它和你的 `RegFile`、ROB、Cache 分别是什么关系？
3. 为什么你的模拟器没有 PRF 也能正确 Tomasulo？提交时值从哪里来？
4. RTL 里 `dest_tag` 和 `rob_idx` 分别是什么？CDB 广播的是哪个？
5. 你的模拟器每拍一个 CDB；当前为什么需要两个？lane1 为什么只能 ALU？
6. 你的 BranchRS/BU 在当前 RTL 里对应什么？为什么没有独立 BU？
7. 你的 DMEM 8 entry/3 轮；P1/当前 RTL 各是什么内存模型？
8. a0/a1 是什么？为什么 load/store 不经过它们？
9. hint/lookahead 是投机吗？如果 hint 错了会怎样？
10. 你的模拟器提交时写 RegFile；RTL 提交时写什么？为什么不需要写 PRF？
11. 为什么 squash 用 32-bit seq 而不是 rob_tag/rob_idx？
12. 当前 104 分用哪套配置？默认配置为什么跑不出这个分数？

---

## 14. Day 2 预告

Day 2 开始读当前后端的第一个真正的模块：**IQ + PRF + CDB**。

会回答：

- RS 怎么从 8 项里每拍选 2 条、怎么保证不选同一条两次；
- 你的 `ArithRS/BranchRS` 合并成一个 IQ 后，lane0/lane1 的限制怎么写；
- src tag/ready 怎么被 CDB 唤醒；为什么 dispatch 同拍也要旁路；
- PRF 为什么有 6 个读口、为什么 4 个预译码；预译码和你的 RegFile 读有什么不同；
- 双 CDB 怎么仲裁，hint 到底保证什么。

今天的任务：把第 11 节的 6 件事用自己的话复述一遍；如果 PRF 那一条还说不清，
先回到第 2 节，不要急着看 Verilog。

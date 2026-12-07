# Day 1：从你的 Tomasulo 五级流水，到现在的后端

> 这份文档假设你只熟悉一件事：你写过一个 **Tomasulo 乱序、单发射、
> 五级流水** 的 RISC-V CPU 模拟器。其他都不假设。
>
> 今天不读代码细节，也不背信号名。今天只回答一个问题：
>
> **“我原来那个单发射 Tomasulo 模拟器，为什么现在变成了这么复杂的东西？
> 每一层复杂度是被什么问题逼出来的？”**
>
> 代码细节从 Day 2 开始看。今天先把“变化的故事”讲通。

---

## 1. 先把你原来的 CPU 说清楚

你写过的模拟器，核心大概是：

```text
IF → ID（译码 + 重命名）→ 发射到 RS/ROB → 操作数 ready 后执行
   → 结果走 CDB → ROB 按序提交
```

其中：

- **单发射**：每个周期最多选一条指令去执行，所以 IPC 上限是 1。
- **Tomasulo**：指令在 RS 里等操作数，操作数 ready 后才能执行；
  执行完把 `(tag, value)` 广播到 CDB，唤醒等这个 tag 的 RS。
- **ROB**：记录程序序，保证按序提交；分支预测错时按 ROB 回滚。
- **LSQ**：load/store 的地址消歧、store 提交后写内存。
- **分支预测**：预测方向/目标，错了 flush 前端。
- **寄存器**：RAT 把架构寄存器映射到物理寄存器；PRF 存值。

你的模拟器里，“一级”是一个函数调用：IF 调 ID，ID 调 issue，
issue 调 ALU，ALU 把结果写 CDB。**模块之间没有真实的时钟边界，也没有
反压/队列**；内存也只是一个数组或固定延迟模型。

真实的 RTL 不能这样。今天所有复杂度的根源，就是把“函数调用”换成
“每个周期只能做有限事情的硬件”，同时还要满足课程的性能/面积/频率指标。

---

## 2. 当前版本到底变成了什么样

先看三个时间点：

| 版本 | 形态 | IPC | 面积 | 频率 |
| --- | --- | ---: | ---: | ---: |
| P1（`0d6e07f`） | 单发射，1 ALU / 1 LSU / 1 CDB，无 D$ | 0.1689 | 17.2k µm² | 64 MHz |
| P2（`a95a938`） | 双发射，双 I$ bank，2 CDB，流水化访存 | 0.5507 | 24.3k µm² | 56 MHz |
| 当前 main（`a8dc191`） | 双发射 + D$/line cache + 大量时序优化 | 1.105 | 32.6k µm² | 510 MHz |

当前高性能 profile 满足课程第三档（IPC > 1.0985、面积 < 36k、频率 ≥ 300MHz），
再加上 500MHz 档的加分，对应约 **104 分**。默认配置是面积优先的小配置
（ROB16/PRF48、cache 关闭），跑不出这组数字；这是两套 profile，代码还是
同一套 RTL。

**为什么不能停在 P1？** 因为 P1 只是把“你的模拟器”翻译成了能综合的
Verilog：单发射、无 D$、一次一个 load、每个数据访问走 10 拍 AXI。
它能跑对，但 IPC 只有 0.17，性能分是 0。

**为什么不能只做双发射？** 双发射只能把 IPC 上限从 1 提到 2；实际还会被
分支、依赖、load 延迟拖住。P2 双发射后 IPC 只有 0.55，因为内存仍然是
10 拍一次、没有 D$。所以后面还有缓存和时序优化。

---

## 3. P1：你的模拟器最直接的 RTL 版本

P1 的代码结构几乎就是你的模拟器的硬件化：

| 你模拟器里的东西 | P1 文件 |
| --- | --- |
| IF/IS + PC + 分支预测 | `frontend_ooo.sv`、`icache_pipe.sv`、`bpu.sv`、`pc_unit.sv` |
| decoder | `decoder.sv` |
| RAT/rename | `rename.sv` |
| ROB + commit | `rob.sv`、`commit.sv` |
| RS | `issue_queue.sv` |
| 物理寄存器堆 | `prf.sv` |
| CDB | `cdb.sv` |
| ALU / 除法 | `alu.sv`、`divider.sv` |
| LSU + LSQ + 内存 | `lsu.sv`、`lsq.sv`、`mem_subsystem.sv`、`axi_mem_if.sv` |
| Top | `core_ooo.sv`、`backend_ooo.sv`、`student_top_ooo.sv` |

P1 的关键特点：

- `CPU_ISSUE_WIDTH=1`：rename/ROB/commit 一次一条；
- `backend_ooo` 里的 IQ `IW=1`：每拍最多发一条；
- 1 个 ALU、1 个 LSU、1 条 CDB；
- LSU 一次只允许一个 load 在等待/在途/待写回；
- 没有 D$；所有 load/store 和 I$ 回填共享同一条单事务 AXI，每次约 10 拍；
- 分支预测在 I$ 响应之后才查，预测 taken 时下一拍才切 PC，会多一个气泡。

P1 的 IPC 低，主要是四个原因：

1. 前端 slot 是“填满再取走”，W=1 时一条指令至少 2 拍；
2. 没有 D$，每次 load/store 都等 AXI；
3. 分支 taken 有额外取指气泡；
4. load 串行，一次只有一个。

**P1 是理解当前版本最好的起点**，因为它还能和你的 Tomasulo 模拟器一一对应。
建议你在 Day 1 只对照 P1 看“结构”，不要在 P1 里陷太久。

---

## 4. 变化一：从“固定五级流水”变成“队列驱动的乱序核”

你的模拟器里，IF/ID/EX/MEM/WB 是一条统一流水线：同一拍所有级一起前进，
某一级 stall 就整条流水线停。

当前 RTL 不是这样。它被拆成了前后两半：

```text
core_ooo（前端/提交）  ── dispatch ──→  backend_ooo（执行/存储）
      ↑                                  │
      └──── commit / squash / br_update ─┘
```

前后端各自有独立的队列和反压：

- 前端有 fetch FIFO、decode FIFO；
- 后端有 dispatch 的 skid/tail 缓冲、IQ、a0/a1 执行缓冲、load 结果 FIFO、
  LSQ；
- 每个队列都可以独立停、独立排空。

所以现在**没有“第几级”这个概念**了。一条指令可能在前端队列里等，
可能在 IQ 里等源操作数，可能在 a0/a1 里等一个周期，可能在 LSQ 里等
更老的 store，可能在 load 结果队列里等 CDB。它的延迟是变化的。

**为什么要这样？** 因为内存延迟是 10 拍、后端可能反压、前端可能被分支
清空。如果还像模拟器那样“整条流水线一起 stall”，后端一慢前端就全停，
性能会很差。队列让每个部分可以各自缓冲、各自前进。

这也是为什么你会看到 `skid`/`tail` 这种词：它们只是**dispatch 的两级
缓冲**，不是新的流水级。前端把一组 rename 好的 uop 通过 `dispatch` 总线
送过来，后端先收进 skid；skid 能排空就排空，不能就留着；再收一组就进
tail；tail 也满了才拉低 `backend_ready` 让前端停。

---

## 5. 变化二：单发射 → 双发射

你的模拟器每拍最多选 1 条指令执行。当前版本每拍最多选 2 条，所以 IPC
上限从 1 变成 2。

为了支持这个“2”，下面这些都要成对/加宽：

- 前端每拍取 2 条（双 I$ bank）；
- decode/rename/ROB/commit 一次处理 2 条（W=2）；
- IQ 一次选 2 条 ready 的（IW=2）；
- 2 个 ALU；
- 2 条 CDB（否则两条 ALU 结果同一拍写不回去）；
- PRF 2 个写口；
- 唤醒/完成一次可能要处理两条。

但“双发射”不是简单复制两份。当前实现有一个重要限制：

> **lane 0 可以做任意操作（ALU/load/store/div/branch），
> lane 1 只做普通写回 ALU。**

为什么？因为后端只有一个 LSU、一个 divider、一个分支解析口。如果 lane1
也能 load/store/div/branch，就要再做第二套 LSU、第二套访存排序、第二个
`br_update`、第二套 complete，面积和复杂度都会爆炸。现在把 lane1 限制成
普通 ALU，既拿到了“两条独立 ALU 指令同拍执行”的主要收益，又不用复制
最贵的资源。

这个限制带来几个直接后果：

- 分支结果只从 lane0 出，所以 `br_update` 只需要一套；
- store/branch/非写回这类“没有值”的完成只可能来自 lane0，所以
  `complete` 每拍只需要一条；
- lane1 的 ALU 结果一定走 CDB，所以 lane1 不产生 complete。

你会在代码里看到 `lane1_eligible`、`j_lane_ok` 这种名字，它们就是在判断
“这条指令能不能走 lane1”。本质就是上面的限制。

另外，为什么要有 **2 条 CDB**？

- 2 个 ALU 可能同一拍各算出一个结果；
- 如果只有 1 条 CDB，一个结果要等下一拍才能广播，写回带宽不够；
- 2 条 CDB 让两个结果同拍写回，PRF 也相应有 2 个写口。

但双 CDB 会让唤醒逻辑变复杂：一条指令的两个源可能分别来自两条 CDB，
rename/IQ/ROB 要能同拍处理多个 tag。这是 Day 2 的内容。

---

## 6. 变化三：内存从“一个数组”变成“带 Cache 的存储系统”

在模拟器里，load/store 通常就是访问一个数组，延迟固定，一条指令访问完
就完了。RTL 里不是这样：

- 外部是 AXI4-Lite，一次事务约 10 拍；
- I$ 回填和 D$ miss 都要占用这条 AXI；
- 一条 AXI 事务一次只能传一个 32-bit 字；
- 如果一次只有一个 load 在途，CPU 大部分时间都在等内存。

P1 就是这种状态：load 串行、无 D$，所以 qsort/pi 这类程序 IPC 只有 0.1–0.2。

当前版本在内存上做了四层变化：

1. **load 流水化**：允许多个 load 同时在途，响应按序返回。
2. **LSQ 地址消歧 + store-to-load forwarding**：如果 load 和更老的 store
   同地址，且 store 数据已经知道，就直接转发，不等 store 写内存。
3. **Cache**：
   - LSU 里有一个很小的读 cache（4 组 × 2 路 × 4B），命中时 load 不用
     走 AXI；
   - top 里有一个 32B 行、16KiB 的 line cache，负责更大的空间局部性；
   - I$ 也有双 bank 和 line 预取。
4. **多 outstanding AXI**：mem_subsystem/axi_mem_if 允许同时有多笔读/写，
   响应按请求顺序返回，用 owner FIFO 区分是 I$、load 还是 store。

为什么 store 不能像模拟器里那样“执行完就写内存”？

- store 在架构上只有 **commit 之后**才能改内存；否则分支预测错时，
  已经写下去的值无法恢复。
- 所以 store 执行时只产生 `complete`（表示“这条指令算完了”），
  真正写内存是在 commit 之后由 LSQ 的 drain 完成。
- 为了保证同一地址的 load/store 顺序，LSQ 要记录地址、数据、是否已提交、
  是否已发送；load 查询更老 store 的地址是否已知、是否同字、是否已经
  写完。这就是 LSQ 复杂度的来源。

这部分对应你模拟器里的 LSQ/DMEM，但真实实现多了：多 outstanding、
forwarding、store buffer、cache 一致性、ordered store drain 等。Day 4/5/6
会拆开讲。

---

## 7. 变化四：为了频率，把长组合路径切开

这是你看当前代码最容易“懵”的部分。P1 只有 64MHz，当前 510MHz；为了
频率，团队把很多“本来一拍做完”的事情拆到了两拍，或者用“保证提示”
提前调度。

### 7.1 a0/a1 执行缓冲

在你的模拟器里，RS 选出一条指令后，同拍读寄存器、算 ALU、写 CDB，是
一个函数调用。在 RTL 里这条组合路径太长：

```text
IQ 选择 → PRF 读 → ALU → 结果缓冲 → CDB
```

当前实现把它切成两拍：

```text
第一拍：IQ 选中 → 写入 a0（lane0 非访存）或 a1（lane1 ALU）
第二拍：从 a0/a1 读 PRF → ALU → 结果缓冲
```

`a0`/`a1` 不是新的寄存器堆，它们只是**执行前的暂存寄存器**。代价是每条
ALU 指令多一拍延迟，收益是组合路径变短，频率能上去。load/store 不走
a0/a1，直接从 IQ 去 LSU，避免 LSU 的所有权/死锁问题。

### 7.2 预译码 PRF

普通 PRF 读是“6-bit tag → 64 选 1 的大 mux”。当前实现让 a0/a1 在入队时
就把 tag 译成 one-hot，读口只做 OR 归约，再按 bank 分组归约。这样缩短了
PRF 读 + ALU 的路径。Day 2 会看到 `PREDECODED_READS` 和 `prf_read_bank`。

### 7.3 乘法器

P1 的 `alu.sv` 直接写 `a*b` 和组合除法，综合出来面积/频率都很差。
当前版本：

- 乘法改成 Booth 部分积 + pseudo-Wallace 压缩树，再做一个分组前缀进位；
- 除法从 ALU 拿出去，只保留多周期 `divider.sv`；
- ALU 通过参数 `ENABLE_DIV=0` 不再生成组合除法。

这是纯实现优化，不改变 M 扩展的语义。

### 7.4 CDB hint / lookahead

当前后端有一堆 `hint`、`lookahead` 信号。名字很吓人，但本质可以这样理解：

> 有些结果已经在结果缓冲里，**这一拍一定会写到 PRF/CDB**。
> 与其等下一拍 CDB 广播后再唤醒消费者，不如提前告诉 IQ：
> “这个 tag 马上就有了，你可以先把消费者选进执行缓冲。”

这不是分支预测，也不是投机执行；它是基于“已经寄存的结果状态”的提前
调度。数据仍然会在正确的时钟沿写 PRF，消费者下一拍才读，所以不会读到
错值。代码里用 `ifndef SYNTHESIS` 的断言保证：如果 hint 说会写但实际
CDB 没写，仿真直接报错。

你会在 Day 2/3 看到 `cdb_hint_ready`、`EXECUTION_LOOKAHEAD`、
`MEMORY_BASE_LOOKAHEAD`、`DISPATCH_ALU_BYPASS` 等。今天只需要把它们
归为“频率/IPC 优化”，不要试图手推每个布尔式。

### 7.5 固定槽位 ROB / 32-bit seq / 组合 recover

P1 的 ROB 是循环缓冲 + 扫全表；恢复时按 head+age 旋转。当前改成固定
物理槽位比较、one-hot 选择、年龄关系预计算，目的是减少 32 项大 mux 和
32-bit 比较进入关键路径。squash 也从 rob_idx 改成统一的 32-bit dispatch
seq，避免循环窗口回绕问题。Day 3/Day 7 再细看。

---

## 8. 为什么代码看起来这么“复杂”

因为这些优化不是独立的，它们会互相制造新问题：

- 双发射 → 两个结果、两个唤醒、两个 complete 来源；
- 双 CDB → 同拍多个 tag 的唤醒/恢复竞态；
- 频率 staging（a0/a1）→ 结果晚一拍，hint 要保证不会提前用错；
- cache/多 outstanding → 响应可能乱序返回，需要 owner FIFO/序号；
- store buffer → load 必须和更老 store 做地址消歧/forwarding；
- 分支恢复 → 前端 fetch FIFO、后端 IQ、a0/a1、LSU、LSQ、cache 全部要
  按 seq 清年轻项。

所以当前 `backend_ooo.sv` 有 1300 多行，LSU/LSQ 各几百行，不是因为它
“想写得复杂”，而是每个性能/频率问题都留下了一个结构。

**复习策略**：先记住每个结构“解决什么问题”，再记它“怎么保证正确性”。
不要从最长 `always_comb` 的第一行开始读。

---

## 9. 当前后端文件，用你的话解释

| 文件 | 在你的模拟器里对应什么 | 现在多了什么 |
| --- | --- | --- |
| `backend_ooo.sv` | 执行/写回部分的顶层 | dispatch skid/tail、a0/a1 缓冲、complete FIFO、双 CDB 源、squash 过滤 |
| `issue_queue.sv` | RS | 双 lane 选择、年龄矩阵、lane1 只 ALU、load/store 预填、lookahead |
| `prf.sv` | 物理 RegFile | 6 读口/2 写口、预译码、banked read |
| `cdb.sv` | CDB | 2 条 lane、轮转仲裁、hint/保证写回 |
| `alu.sv` | ALU | Booth-Wallace 乘法、ENABLE_DIV=0、前缀进位 |
| `divider.sv` | 多周期除法 | 独立 busy/done、squash discard |
| `lsu.sv` | LSU + 部分 LSQ 控制 | 多 outstanding load、LSQ 查询、forwarding、读 cache、store 预填 |
| `lsq.sv` | LSQ | 快照查询、年龄矩阵、store 数据捕获、ordered drain |
| `mem_subsystem.sv` | DMEM | 多客户仲裁、line cache、多 outstanding AXI |
| `axi_mem_if.sv` | 内存接口 | AXI4-Lite 五通道、读写队列/信用 |

`skid/tail`、`a0/a1`、`complete FIFO`、`hint` 这些在你的模拟器里没有，
是 RTL 的时钟/频率/双发射带来的“胶水结构”。

---

## 10. 一条 ALU 指令现在怎么走

把“你的五级 Tomasulo”与“当前 RTL”并排看：

| 步骤 | 你的模拟器 | 当前 RTL | 为什么要变 |
| --- | --- | --- | --- |
| 取指 | IF 取一条 | 双 bank I$ 取 1–2 条，进 fetch FIFO | 双发射需要带宽；FIFO 吸收后端反压 |
| 译码/rename | ID 里做 | 两个 decoder + rename 两条 lane | 双发射 |
| 分派 | 直接进 RS/ROB | `dispatch` 总线 → skid/tail → IQ/ROB | 前后端是独立时钟域，需要队列/反压 |
| 发射 | RS 选一条 | IQ 选最多两条，lane1 只 ALU | 双发射 |
| 读寄存器/执行 | RS 读 RegFile + ALU 同拍 | IQ 选中 → a0/a1 暂存 → 下一拍 PRF 读 + ALU | 缩短组合路径，提频率 |
| 写回 | 一条 CDB | 2 条 CDB，4 个结果源（ALU0/ALU1/load/div） | 两个 ALU 结果要同拍写 |
| 完成 | CDB/完成信号 | 有值走 CDB，无值走 complete FIFO | store/branch 没有 value，不需要占 CDB |
| 提交 | ROB 头 | ROB 头 + 32-bit seq/squash；分支要 br_update | 循环窗口回绕、精确恢复 |

### load 的简化版故事

```text
IQ 发射 load
  → LSU 把地址/seq/tag 放进 pending load 槽
  → 查 LSQ：更老 store 地址未知/同字未写完？等
  → 否则查读 cache：命中直接出结果；miss 发 AXI
  → 响应按序进结果 FIFO，必要时直接旁路到 CDB
  → ROB done，commit 时释放 LSQ
```

和你的模拟器相比，多了：pending 槽（不是一次一个 load）、LSQ 快照查询、
forwarding、read cache、多 outstanding、按序响应。

### store 的简化版故事

```text
IQ 发射 store
  → 填 LSQ（地址、数据、掩码），发 complete（不是写内存）
  → commit 后 LSQ 才选它去 drain
  → 写 AXI，响应回来才释放 LSQ
```

多了：store buffer/ordered drain、地址预填、数据晚到捕获、cache 失效。

### 分支的简化版故事

```text
分支在 lane0 执行
  → 同拍产生 br_update（tag/pc/taken/target）
  → ROB 用 tag 找到表项，和预测比较
  → 不一致：redirect 前端 + squash 后端
```

和你的模拟器相比，多了：前后端两套 flush、32-bit seq、complete 与
br_update 分离、a0/a1/IQ/LSU/LSQ 的年轻项清理。

---

## 11. 今天真正要记住的 6 件事

1. **P1 = 你的模拟器的 RTL 版**：单发射、1 CDB、无 D$，用来建立对应关系。
2. **当前版本是队列驱动，不是固定五级**：前后端独立反压，`skid/tail`、
   IQ、a0/a1、结果 FIFO、LSQ 都是队列/缓冲。
3. **双发射不是复制两份**：lane1 只做普通 ALU；只有 1 个 LSU/divider/
   分支端口；complete/br_update 只有 lane0。
4. **内存不再是一个数组**：多 outstanding AXI、D$/line cache、LSQ 消歧/
   forwarding、store 只 commit 后写内存。
5. **频率优化会把一拍切成两拍**：a0/a1、预译码 PRF、Booth 乘法、CDB
   hint/lookahead 都是为了 510MHz，不改变架构语义。
6. **复杂度来自交互**：双发射 × 双 CDB × cache × squash 互相制造竞态，
   所以代码长；复习时先看“解决什么问题”，再看“怎么保正确性”。

---

## 12. 今天不用懂的东西

先跳过，Day 2–7 再回来：

- `cdb_hint_ready`、`cdb_compute_hint` 的具体布尔式；
- IQ 年龄矩阵 `older[i][j]` 的每一位怎么更新；
- LSQ 的 pairwise age、snapshot、数据捕获细节；
- `load_line_cache` 的 2 个 MSHR、8 bank、poison fill；
- Booth 乘法器的 17 个 digit / Wallace 压缩；
- ROB 固定槽位/one-hot 完成搜索/恢复 RAT 选择树；
- 具体参数（ROB16/32、PRF48/64、cache index）和 PPA 数字。

今天只做一件事：**能把 P1 和当前版本的变化讲成一个有因果关系的故事**。

---

## 13. 自测问题（概念级）

1. 你的模拟器每拍最多执行一条；当前 RTL 为什么能每拍发两条？哪条 lane
   有限制？
2. 为什么当前版本需要 `skid/tail`，而你的模拟器不需要？
3. a0/a1 是什么？为什么它们会让 IPC 稍微变差，但团队还是要加？
4. 为什么双发射需要第二条 CDB？为什么不是所有完成都走 CDB？
5. 为什么 store 不能执行完就写内存？commit/drain 各干什么？
6. 为什么要有 D$/line cache？没有它们时性能瓶颈在哪？
7. 为什么 load 要和更老 store 做地址消歧？forwarding 解决什么？
8. 为什么 squash 不能只用 rob_idx？32-bit seq 解决什么？
9. hint/lookahead 是投机吗？如果 hint 错了，功能会不会错？
10. 为什么当前代码比 P1 复杂这么多？请用“双发射/内存/频率/恢复”四个词
    各说一句。

---

## 14. Day 2 预告

Day 2 开始看第一个真正的后端模块：**IQ + PRF + CDB**。

会回答：

- RS 怎么从 8 项里每拍选 2 条，且不选同一条两次；
- lane1 的“只能 ALU”在代码里怎么表达；
- 源 ready 怎么被 CDB 唤醒，为什么 dispatch 同拍也要旁路；
- 为什么 PRF 有 6 个读口、为什么 4 个要预译码；
- 双 CDB 怎么仲裁，`hint` 到底保证什么。

今天的任务：把第 11 节的 6 件事用自己的话复述一遍；如果哪一条说不通，
先回到对应章节，不要急着看代码。
